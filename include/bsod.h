#ifndef BSOD_H
#define BSOD_H

#include <stdint.h>
/* frame_t is declared in proc.h; keep bsod.h free of that dependency so
 * callers that only need kernel_panic() can include this alone. */

/* The classic CatOS blue screen.  Paints the whole 80x25 text screen blue
 * with white text, prints a STOP code / description / CPU state and then
 * halts the machine forever.  Never returns. */
void bsod_fault(uint32_t vector, uint32_t err, uint32_t eip, uint32_t cs,
                uint32_t cr2, uint32_t eax, uint32_t ebx, uint32_t ecx,
                uint32_t edx, const char *name);

/* Software panic from kernel code (e.g. an unrecoverable filesystem error).
 * `msg` is printed verbatim on the blue screen.  Never returns. */
void kernel_panic(const char *msg);

#endif
