/* elf64.c - static/PIE x86-64 ELF64 loader on the 64-bit ring-3 bridge.
 *
 * The IA-32e PML4 identity-maps the low 1 GiB (virtual == physical), so ELF64
 * PT_LOAD segments are copied to their (bias + p_vaddr) as long as they fall
 * in the user scratch window [ELF64_LO, ELF64_HI): clear of multiboot/BIOS
 * structures (< 1 MiB) and of the 32-bit kernel image (>= 16 MiB).
 *
 * Supports ET_EXEC (bias 0) and ET_DYN/PIE (bias = ELF64_PIE_BASE - min_va),
 * and applies R_X86_64_RELATIVE dynamic relocations from PT_DYNAMIC so PIE
 * code with absolute pointer references works.  A full x86-64 SysV initial
 * stack (argc/argv/envp/auxv) is built just below ELF64_HI, then lm64_run()
 * enters ring-3 and services syscalls via the C bridge until exit().
 */
#include <stdint.h>
#include "longmode.h"
#include "lm64.h"
#include "elf64.h"
#include "fs.h"
#include "fat.h"
#include "mm.h"

/* User scratch window inside the low-1GiB identity map. */
#define ELF64_LO         0x00200000u
#define ELF64_HI         0x00F00000u
#define ELF64_STACKTOP   0x00EC0000u
#define ELF64_PIE_BASE   0x00800000u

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

typedef struct {
    int64_t  d_tag;
    uint64_t d_val;
} __attribute__((packed)) elf64_dyn_t;

typedef struct {
    uint64_t r_offset;
    uint64_t r_info;
    int64_t  r_addend;
} __attribute__((packed)) elf64_rela_t;

#define ELF64_PT_LOAD    1
#define ELF64_PT_DYNAMIC 2
#define ELF64_ET_EXEC    2
#define ELF64_ET_DYN     3
#define ELF64_EM_X86_64  62

#define DT_NULL        0
#define DT_RELA        7
#define DT_RELASZ      8
#define DT_RELAENT     9
#define R_X86_64_RELATIVE 8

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
        (eh->e_type != ELF64_ET_EXEC && eh->e_type != ELF64_ET_DYN) ||
        eh->e_machine != ELF64_EM_X86_64 ||
        eh->e_phentsize < sizeof(elf64_phdr_t) || eh->e_phnum == 0 ||
        eh->e_phoff + (uint64_t)eh->e_phnum * eh->e_phentsize > size) {
        kfree(img); return -6;
    }

    elf64_phdr_t *phs = (elf64_phdr_t *)(img + eh->e_phoff);

    /* Compute load bias: ET_EXEC uses 0; ET_DYN rebases min_va to PIE_BASE. */
    uint64_t min_va = ~0ULL, max_va = 0;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (phs[i].p_type != ELF64_PT_LOAD || phs[i].p_memsz == 0) continue;
        if (phs[i].p_vaddr < min_va) min_va = phs[i].p_vaddr;
        if (phs[i].p_vaddr + phs[i].p_memsz > max_va)
            max_va = phs[i].p_vaddr + phs[i].p_memsz;
    }
    if (min_va == ~0ULL) { kfree(img); return -7; }
    uint64_t bias = (eh->e_type == ELF64_ET_DYN) ? ((uint64_t)ELF64_PIE_BASE - min_va) : 0;
    uint64_t entry = bias + eh->e_entry;
    if (entry < ELF64_LO || entry >= ELF64_HI) { kfree(img); return -7; }

    /* Validate all PT_LOAD segments stay in the user window and in-file. */
    for (int i = 0; i < eh->e_phnum; i++) {
        elf64_phdr_t *ph = &phs[i];
        if (ph->p_type != ELF64_PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_offset + ph->p_filesz > size ||
            bias + ph->p_vaddr < ELF64_LO ||
            bias + ph->p_vaddr + ph->p_memsz > ELF64_HI) {
            kfree(img); return -8;
        }
    }

    uint32_t pml4 = lm64_setup_paging();

    /* Copy PT_LOAD file bytes; zero the BSS tail. */
    for (int i = 0; i < eh->e_phnum; i++) {
        elf64_phdr_t *ph = &phs[i];
        if (ph->p_type != ELF64_PT_LOAD || ph->p_memsz == 0) continue;
        uint8_t *dst = (uint8_t *)(uintptr_t)(bias + ph->p_vaddr);
        uint32_t n = (uint32_t)ph->p_filesz;
        for (uint32_t j = 0; j < n; j++) dst[j] = img[ph->p_offset + j];
        for (uint64_t j = ph->p_filesz; j < ph->p_memsz; j++) dst[j] = 0;
    }

    /* Apply R_X86_64_RELATIVE relocations from PT_DYNAMIC. */
    for (int i = 0; i < eh->e_phnum; i++) {
        if (phs[i].p_type != ELF64_PT_DYNAMIC) continue;
        if (phs[i].p_offset + phs[i].p_filesz > size) { kfree(img); return -9; }
        elf64_dyn_t *dyn = (elf64_dyn_t *)(img + phs[i].p_offset);
        uint32_t ndyn = (uint32_t)(phs[i].p_filesz / sizeof(elf64_dyn_t));
        uint64_t rela_va = 0, rela_sz = 0, rela_ent = sizeof(elf64_rela_t);
        for (uint32_t d = 0; d < ndyn; d++) {
            if (dyn[d].d_tag == DT_NULL) break;
            if (dyn[d].d_tag == DT_RELA)     rela_va = dyn[d].d_val;
            else if (dyn[d].d_tag == DT_RELASZ)  rela_sz = dyn[d].d_val;
            else if (dyn[d].d_tag == DT_RELAENT) rela_ent = dyn[d].d_val;
        }
        if (!rela_va || !rela_sz || rela_ent != sizeof(elf64_rela_t)) continue;
        /* The .rela.dyn array lives inside a loaded PT_LOAD segment, so its
         * runtime address is (bias + rela_va). */
        uint8_t *rp = (uint8_t *)(uintptr_t)(bias + rela_va);
        uint32_t nrel = (uint32_t)(rela_sz / rela_ent);
        for (uint32_t r = 0; r < nrel; r++) {
            elf64_rela_t *re = (elf64_rela_t *)(rp + r * rela_ent);
            uint32_t rtype = (uint32_t)(re->r_info & 0xFFFFFFFFULL);
            if (rtype != R_X86_64_RELATIVE) continue;
            *(uint64_t *)(uintptr_t)(bias + re->r_offset) =
                (uint64_t)(bias + re->r_addend);
        }
    }

    /* x86-64 SysV initial stack, RSP == 8 (mod 16) for GCC C _start.
     * Layout (low->high): argc, argv[0], NULL, envp NULL, auxv pairs,
     * AT_NULL, then argv string at the top. */
    uint64_t *sp = (uint64_t *)ELF64_STACKTOP;
    uint32_t plen = 0;
    while (path[plen] && plen < 128) plen++;
    sp -= (plen + 1 + 15) / 16 * 2;          /* 16-byte units -> 8-byte words */
    uint8_t *str = (uint8_t *)sp;
    for (uint32_t j = 0; j < plen; j++) str[j] = (uint8_t)path[j];
    str[plen] = 0;
    uint64_t argv0 = (uint64_t)(uintptr_t)str;

    /* Place 16 random bytes (AT_RANDOM) and "x86_64" (AT_PLATFORM) on the
     * stack above the argv string; both are 16-byte aligned. */
    sp -= 2;                                  /* 16 bytes for AT_RANDOM */
    uint32_t seed = (uint32_t)entry ^ 0xA5A5A5A5u;
    for (int i = 0; i < 2; i++) {
        seed = seed * 1664525u + 1013904223u;
        put64(sp + i, ((uint64_t)seed << 32) | (seed ^ 0x5A5A5A5Au));
    }
    uint64_t random_ptr = (uint64_t)(uintptr_t)sp;
    sp -= 1;
    uint8_t *plat = (uint8_t *)sp;
    const char *pstr = "x86_64";
    for (int i = 0; i < 6; i++) plat[i] = (uint8_t)pstr[i];
    plat[6] = 0;
    uint64_t platform_ptr = (uint64_t)(uintptr_t)sp;

    /* auxv (pairs of tag/value), terminated by AT_NULL. */
    uint64_t aux[][2] = {
        { 3, bias + eh->e_phoff },            /* AT_PHDR */
        { 4, eh->e_phentsize },               /* AT_PHENT */
        { 5, eh->e_phnum },                   /* AT_PHNUM */
        { 6, 4096 },                          /* AT_PAGESZ */
        { 7, 0 },                             /* AT_BASE (no interp) */
        { 8, 0 },                             /* AT_FLAGS */
        { 9, entry },                         /* AT_ENTRY */
        { 11, 0 }, { 12, 0 }, { 13, 0 }, { 14, 0 }, /* AT_UID/EUID/GID/EGID */
        { 15, platform_ptr },                 /* AT_PLATFORM */
        { 16, 0 },                            /* AT_HWCAP */
        { 17, 100 },                          /* AT_CLKTCK */
        { 23, 0 },                            /* AT_SECURE */
        { 25, random_ptr },                   /* AT_RANDOM */
        { 31, argv0 },                        /* AT_EXECFN */
        { 0, 0 }                              /* AT_NULL */
    };
    int naux = (int)(sizeof(aux) / sizeof(aux[0]));
    sp -= naux * 2;
    for (int k = 0; k < naux; k++) {
        put64(sp + k * 2, aux[k][0]);
        put64(sp + k * 2 + 1, aux[k][1]);
    }
    sp -= 1; put64(sp, 0);                    /* envp terminator */
    sp -= 2; put64(sp, argv0); put64(sp + 1, 0); /* argv[0], NULL */
    sp -= 1; put64(sp, 1);                    /* argc */
    uint64_t rsp = (uint64_t)(uintptr_t)sp;
    rsp = (rsp & ~15ULL) - 8ULL;              /* GCC C _start: RSP == 8 mod 16 */

    uint32_t e32 = (uint32_t)entry;
    kfree(img);
    return lm64_run(pml4, e32, (uint32_t)rsp);
}
