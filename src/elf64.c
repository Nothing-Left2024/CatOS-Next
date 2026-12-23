/* elf64.c - static x86-64 ELF64 (ET_EXEC) loader on the 64-bit ring-3 bridge.
 *
 * The IA-32e PML4 identity-maps the low 1 GiB (virtual == physical), so ELF64
 * PT_LOAD segments are copied straight to their p_vaddr as long as they fall
 * in the user scratch window [ELF64_LO, ELF64_HI): clear of multiboot/BIOS
 * structures (< 1 MiB) and of the 32-bit kernel image (>= 16 MiB).
 * A minimal x86-64 SysV initial stack (argc/argv/envp/auxv) is built just
 * below ELF64_HI, then lm64_run() enters ring-3 and services syscalls via the
 * C bridge until exit().
 */
#include <stdint.h>
#include "longmode.h"
#include "lm64.h"
#include "elf64.h"
#include "fs.h"
#include "fat.h"
#include "mm.h"

/* User scratch window inside the low-1GiB identity map. */
#define ELF64_LO       0x00200000u
#define ELF64_HI       0x00F00000u
#define ELF64_STACKTOP 0x00EC0000u

typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint64_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} __attribute__((packed)) elf64_ehdr_t;

typedef struct {
    uint32_t p_type;
    uint32_t p_flags;
    uint64_t p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_align;
} __attribute__((packed)) elf64_phdr_t;

#define ELF64_PT_LOAD 1
#define ELF64_ET_EXEC 2
#define ELF64_EM_X86_64 62

/* Write a 64-bit little-endian word into the identity-mapped user stack. */
static void put64(uint64_t *p, uint64_t v) { *p = v; }

int elf64_run(const char *path) {
    if (!path || !lm_supported()) return -1;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) return -2;
    if (size < sizeof(elf64_ehdr_t) || size > 2 * 1024 * 1024) return -3;
    uint8_t *img = (uint8_t *)kmalloc(size + 8);
    if (!img) return -4;
    if (fat_read_file(clus, size, (char *)img) != 0) { kfree(img); return -5; }

    elf64_ehdr_t *eh = (elf64_ehdr_t *)img;
    if (eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F' ||
        eh->e_ident[4] != 2 || eh->e_ident[5] != 1 ||
        eh->e_type != ELF64_ET_EXEC || eh->e_machine != ELF64_EM_X86_64 ||
        eh->e_phentsize < sizeof(elf64_phdr_t) || eh->e_phnum == 0 ||
        eh->e_phoff + (uint64_t)eh->e_phnum * eh->e_phentsize > size) {
        kfree(img); return -6;
    }
    if (eh->e_entry < ELF64_LO || eh->e_entry >= ELF64_HI) {
        kfree(img); return -7;
    }

    /* Validate all PT_LOAD segments stay in the user window and in-file. */
    for (int i = 0; i < eh->e_phnum; i++) {
        elf64_phdr_t *ph = (elf64_phdr_t *)(img + eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != ELF64_PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_offset + ph->p_filesz > size ||
            ph->p_vaddr < ELF64_LO ||
            ph->p_vaddr + ph->p_memsz > ELF64_HI ||
            ph->p_paddr != ph->p_vaddr) {
            kfree(img); return -8;
        }
    }

    uint32_t pml4 = lm64_setup_paging();

    /* Copy PT_LOAD file bytes; zero the BSS tail. */
    for (int i = 0; i < eh->e_phnum; i++) {
        elf64_phdr_t *ph = (elf64_phdr_t *)(img + eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != ELF64_PT_LOAD || ph->p_memsz == 0) continue;
        uint8_t *dst = (uint8_t *)(uintptr_t)ph->p_vaddr;
        uint32_t n = (uint32_t)ph->p_filesz;
        for (uint32_t j = 0; j < n; j++) dst[j] = img[ph->p_offset + j];
        for (uint64_t j = ph->p_filesz; j < ph->p_memsz; j++) dst[j] = 0;
    }

    /* x86-64 SysV initial stack, 16-byte aligned RSP at argc.
     * Layout (low->high): argc, argv[0], NULL, envp NULL, auxv(AT_NULL),
     * then argv string at the top. */
    uint64_t *sp = (uint64_t *)ELF64_STACKTOP;
    /* Place argv[0] = path string near the top, 16-byte aligned. */
    uint32_t plen = 0;
    while (path[plen] && plen < 128) plen++;
    sp -= (plen + 1 + 15) / 16 * 2;          /* 16-byte units -> 8-byte words */
    uint8_t *str = (uint8_t *)sp;
    for (uint32_t j = 0; j < plen; j++) str[j] = (uint8_t)path[j];
    str[plen] = 0;
    uint64_t argv0 = (uint64_t)(uintptr_t)str;

    /* auxv: AT_NULL (0, 0) -- 2 words */
    sp -= 2; put64(sp, 0); put64(sp + 1, 0);
    /* envp terminator */
    sp -= 1; put64(sp, 0);
    /* argv terminator + argv[0] */
    sp -= 2; put64(sp, argv0); put64(sp + 1, 0);
    /* argc */
    sp -= 1; put64(sp, 1);
    uint64_t rsp = (uint64_t)(uintptr_t)sp;
    /* GCC-compiled C _start expects entry RSP+8 to be 16-aligned (as if
     * entered via call); glibc's assembler _start does `and $-16,%rsp`
     * itself.  RSP == 8 (mod 16) satisfies both. */
    rsp = (rsp & ~15ULL) - 8ULL;

    uint32_t entry = (uint32_t)eh->e_entry;
    kfree(img);
    return lm64_run(pml4, entry, (uint32_t)rsp);
}
