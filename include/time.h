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

/* Phase N1.2: TSC calibration against HPET (cycles per microsecond).
 * tsc_ready() is 0 until tsc_calibrate() succeeds; the conversion helpers
 * then return 0 rather than trusting an uncalibrated TSC. */
uint64_t tsc_now(void);
int      tsc_calibrate(void);
int      tsc_ready(void);
int      tsc_invariant(void);
uint32_t tsc_cycles_to_us10(uint64_t cycles);  /* tenths of a microsecond */
uint32_t tsc_ms_between(uint64_t c0, uint64_t c1);

#endif
