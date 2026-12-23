/* longmode.c - x86-64 long mode foundation.
 *
 * Builds a PAE identity map and drives the 32<->64-bit round-trip in
 * longmode.s.  This is the first stone of the ELF64 / QQ Linux user-space
 * compatibility layer: it proves the CPU can enter long mode, execute 64-bit
 * code, and return safely to the 32-bit kernel without disturbing it.
 *
 * The PAE tables live in static, aligned memory.  Because the kernel is
 * identity-mapped (paging.c maps virtual == physical up to 512 MiB), the
 * address of the PDPT is also its physical address for CR3.
 */
#include <stdint.h>
#include "longmode.h"

/* 4 PDPT entries; entry 0 maps the first 1 GiB via 512 2-MiB PD entries. */
static uint64_t lm_pdpt[4] __attribute__((aligned(32)));
static uint64_t lm_pd[512] __attribute__((aligned(4096)));

int lm_probe(void);
int lm_roundtrip(uint32_t pdpt_phys);

int lm_supported(void) {
    return lm_probe() == 0;
}

/* Set up a PAE identity map for the low 1 GiB using 2-MiB pages, then
 * perform the long-mode round-trip.  Returns 0 on success, -1 on failure. */
int lm_selftest(void) {
    if (!lm_supported()) return -1;

    for (int i = 0; i < 4; i++) lm_pdpt[i] = 0;
    for (int i = 0; i < 512; i++) {
        /* PAE PD entry: phys | P(0x1) | RW(0x2) | PS(0x80) = 0x83. */
        lm_pd[i] = ((uint64_t)i << 21) | 0x83ULL;
    }
    lm_pdpt[0] = (uint64_t)(uintptr_t)&lm_pd[0] | 0x01ULL;

    return lm_roundtrip((uint32_t)(uintptr_t)&lm_pdpt[0]);
}
