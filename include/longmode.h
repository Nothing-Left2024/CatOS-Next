#ifndef LONGMODE_H
#define LONGMODE_H

#include <stdint.h>

/* 1 when the CPU advertises IA-32e / long mode (CPUID.80000001.EDX.LM). */
int lm_supported(void);

/* Build a PAE identity map and run a 32->64->32-bit round-trip.
 * Emits "LM64_OK" to COM1 on success, "LM64_FAIL" on failure.
 * Returns 0 on success, -1 if unsupported. */
int lm_selftest(void);

#endif
