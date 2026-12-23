/* lm64.c - 64-bit user-mode execution primitive.
 *
 * Sets up an IA-32e 4-level PML4 identity map for the low 1 GiB (2-MiB
 * pages, user-accessible) and hands a tiny hand-assembled 64-bit user program
 * to lm64_run() in lm64.s.  The user program issues syscall write(1, msg, len)
 * and syscall exit(0), proving the full 64-bit ring-3 -> ring-0 -> ring-3 ->
 * 32-bit-kernel path.  This is the foundation for the ELF64 loader and,
 * ultimately, running Linux x86-64 user space.
 */
#include <stdint.h>
#include "longmode.h"
#include "lm64.h"

/* 4-level IA-32e tables, aligned to their hardware requirements. */
static uint64_t lm64_pml4[512] __attribute__((aligned(4096)));
static uint64_t lm64_pdpt[512] __attribute__((aligned(4096)));
static uint64_t lm64_pd[512]   __attribute__((aligned(4096)));

/* Fixed, identity-mapped scratch area below the kernel image (0x1000000)
 * and above boot/multiboot structures (< 1 MiB). */
#define LM64_USER_CODE  0x00800000u
#define LM64_USER_MSG   0x00801000u
#define LM64_USER_STACK 0x00802000u

int lm64_run(uint32_t pml4_phys, uint32_t user_entry, uint32_t user_rsp);

/* Hand-assembled x86-64 user program:
 *   write(1, msg, 13); exit(0);
 * Uses the Linux x86-64 syscall ABI (rax=nr, rdi/rsi/rdx=args, syscall). */
static const uint8_t user_prog[] = {
    0x48, 0xc7, 0xc0, 0x01, 0x00, 0x00, 0x00,         /* mov $1, %rax  (write) */
    0x48, 0xc7, 0xc7, 0x01, 0x00, 0x00, 0x00,         /* mov $1, %rdi  (stdout) */
    0x48, 0xc7, 0xc6, 0x00, 0x10, 0x80, 0x00,         /* mov $0x801000, %rsi */
    0x48, 0xc7, 0xc2, 0x0d, 0x00, 0x00, 0x00,         /* mov $13, %rdx */
    0x0f, 0x05,                                       /* syscall */
    0x48, 0xc7, 0xc0, 0x3c, 0x00, 0x00, 0x00,         /* mov $60, %rax (exit) */
    0x48, 0x31, 0xff,                                 /* xor %rdi, %rdi */
    0x0f, 0x05,                                       /* syscall */
    0xf4                                              /* hlt (unreachable) */
};

int lm64_selftest(void) {
    if (!lm_supported()) return -1;

    for (int i = 0; i < 512; i++) {
        lm64_pml4[i] = 0;
        lm64_pdpt[i] = 0;
        lm64_pd[i]   = 0;
    }
    /* PML4[0] -> PDPT, PDPT[0] -> PD, PD[0..511] = 2-MiB identity pages.
     * Flags 0x87 = P | RW | US | PS so 64-bit ring-3 can execute/read. */
    lm64_pml4[0] = (uint64_t)(uintptr_t)&lm64_pdpt[0] | 0x07ULL;
    lm64_pdpt[0] = (uint64_t)(uintptr_t)&lm64_pd[0]   | 0x07ULL;
    for (int i = 0; i < 512; i++)
        lm64_pd[i] = ((uint64_t)i << 21) | 0x87ULL;

    uint8_t *code = (uint8_t *)LM64_USER_CODE;
    for (uint32_t i = 0; i < sizeof(user_prog); i++) code[i] = user_prog[i];
    const char *msg = "LM64_USER_OK\n";
    uint8_t *msgp = (uint8_t *)LM64_USER_MSG;
    for (int i = 0; msg[i]; i++) msgp[i] = (uint8_t)msg[i];
    for (uint32_t i = 0; i < 64; i++) ((uint8_t *)LM64_USER_STACK)[i] = 0;

    return lm64_run((uint32_t)(uintptr_t)&lm64_pml4[0],
                    LM64_USER_CODE, LM64_USER_STACK);
}
