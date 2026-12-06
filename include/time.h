#ifndef TIME_H
#define TIME_H

#include <stdint.h>

/* Phase N1.1: monotonic time from the HPET.
 *
 * The RTC only has one-second resolution and moves backwards when someone
 * sets the clock, so it cannot drive timeouts or scheduling measurements.
 * The HPET ticks at a fixed rate and never jumps.
 */

/* Probe and start the HPET main counter.  Returns 1 on success; on failure
 * time_ns() falls back to the PIT tick counter (10 ms granularity). */
int hpet_init(void);

/* Nanoseconds since boot, monotonic. */
uint64_t time_ns(void);

/* Milliseconds since boot. */
uint64_t time_ms(void);

/* HPET counter frequency in Hz (0 when the fallback is active). */
uint32_t hpet_hz(void);

/* 1 when the HPET is driving the clock, 0 when falling back to the PIT. */
int hpet_active(void);

#endif
