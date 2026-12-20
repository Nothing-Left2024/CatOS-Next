/* hpet.c - HPET main counter as the monotonic clock source (plan step N1.1).
 *
 * The HPET lives in memory-mapped I/O, not in PCI config space, so the only
 * way to find it without ACPI table walking is the architectural default
 * address 0xFED00000.  We validate it by reading the capability register:
 * a real HPET reports a non-zero revision, a non-zero comparator count and a
 * non-zero period, and the reserved bits must be clear.
 */
#include "time.h"
#include "paging.h"
#include "klog.h"

#define HPET_DEFAULT_BASE   0xFED00000u
#define HPET_REG_CAP        0x000u      /* general capabilities, 64-bit */
#define HPET_REG_CONFIG     0x010u      /* general configuration, 64-bit */
#define HPET_REG_COUNTER    0x0F0u      /* main counter, 64-bit */

#define HPET_PERIOD_FS_MAX  1000000000u  /* 1 us per tick: nothing slower is real */

static uint64_t hpet_base;
static uint32_t hpet_period_fs;
static uint32_t hpet_ticks_per_sec;
static int      hpet_ok;

/* Freestanding kernels are not linked against libgcc, so a plain 64-bit
 * division would leave an undefined __udivdi3 reference.  This is the
 * classic shift-and-subtract long division; it costs ~64 iterations, which
 * is fine for a clock read and far cheaper than pulling in libgcc. */
static uint64_t udiv64(uint64_t n, uint64_t d) {
    if (!d) return 0;
    uint64_t q = 0;
    int sh = 0;
    while (!(d & (1ull << 63)) && (d << 1) <= n) { d <<= 1; sh++; }
    for (; sh >= 0; sh--) {
        if (n >= d) { n -= d; q |= 1ull << sh; }
        d >>= 1;
    }
    return q;
}

static volatile uint64_t *reg(uint32_t off) {
    return (volatile uint64_t *)(uintptr_t)(hpet_base + off);
}

int hpet_init(void) {
    if (hpet_ok) return 1;

    uint64_t base = HPET_DEFAULT_BASE;
    if (paging_enabled() && paging_map_mmio((uint32_t)base, 4096) != 0) {
        klog_add("HPET", "cannot map 0xFED00000");
        return 0;
    }

    hpet_base = base;
    uint64_t cap = *reg(HPET_REG_CAP);

    /* capability register layout: rev[7:0] comparators[12:8] ... count_size[13]
     * counter_period[63:32] */
    uint32_t rev  = (uint32_t)(cap & 0xFFu);
    uint32_t comp = (uint32_t)((cap >> 8) & 0x1Fu);
    uint32_t fs   = (uint32_t)((cap >> 32) & 0xFFFFFFFFu);

    if (rev == 0 || rev > 0x40u || comp == 0) {
        hpet_base = 0;
        klog_add("HPET", "no device at 0xFED00000");
        return 0;
    }
    if (fs == 0 || fs > HPET_PERIOD_FS_MAX) {
        hpet_base = 0;
        klog_add("HPET", "implausible period");
        return 0;
    }

    hpet_period_fs     = fs;
    hpet_ticks_per_sec = (uint32_t)udiv64(1000000000000000ull, (uint64_t)fs);

    *reg(HPET_REG_COUNTER) = 0;                 /* start counting from zero */
    *reg(HPET_REG_CONFIG)  = 1;                 /* ENABLE_CNF */
    hpet_ok = 1;
    klog_add("HPET", "main counter running");
    return 1;
}

uint64_t time_ns(void) {
    if (!hpet_ok) {
        /* PIT fallback: proc_ticks() counts 10 ms ticks */
        extern uint32_t proc_ticks(void);
        return (uint64_t)proc_ticks() * 10000000ull;
    }
    uint64_t cnt = *reg(HPET_REG_COUNTER);

    /* Split into whole seconds and a remainder so counter*period never has
     * to be computed directly: cnt can exceed 1e11 after a few hours at
     * 10 MHz and that product would wrap a 64-bit register. */
    uint64_t tps  = hpet_ticks_per_sec;
    if (!tps) return 0;
    uint64_t sec  = udiv64(cnt, tps);
    uint64_t frac = cnt - sec * tps;
    return sec * 1000000000ull + udiv64(frac * (uint64_t)hpet_period_fs, 1000000ull);
}

uint64_t time_ms(void)        { return udiv64(time_ns(), 1000000ull); }
uint32_t hpet_hz(void)        { return hpet_ok ? hpet_ticks_per_sec : 0u; }
int      hpet_active(void)    { return hpet_ok; }

/* ------------------------------------------------------------------ */
/* N1.2: TSC calibration                                              */
/* ------------------------------------------------------------------ */
static uint32_t tsc_per_us;
static int      tsc_ok_flag;
static int      tsc_inv_flag;

static void tsc_cpuid(uint32_t leaf, uint32_t *a, uint32_t *b,
                      uint32_t *c, uint32_t *d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                              : "a"(leaf), "c"(0));
}

uint64_t tsc_now(void) {
    uint32_t lo, hi;
    __asm__ volatile ("rdtsc" : "=a"(lo), "=d"(hi));
    return ((uint64_t)hi << 32) | (uint64_t)lo;
}

int tsc_calibrate(void) {
    uint32_t a, b, c, d;
    tsc_cpuid(0, &a, &b, &c, &d);
    if (a < 1) return 0;
    tsc_cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 4))) return 0;              /* CPUID.1:EDX.TSC */

    tsc_inv_flag = 0;
    tsc_cpuid(0x80000000u, &a, &b, &c, &d);
    if (a >= 0x80000007u) {
        tsc_cpuid(0x80000007u, &a, &b, &c, &d);
        if (d & (1u << 8)) tsc_inv_flag = 1;     /* invariant TSC */
    }
    if (!hpet_ok) return 0;                      /* need the HPET reference */

    if (hpet_ticks_per_sec < 1000u) return 0;
    /* Poll the raw HPET counter directly (no udiv64 inside the sampling
     * window); 100 ms makes the TSC/HPET ratio accurate to well under 1%. */
    uint64_t raw0 = *reg(HPET_REG_COUNTER);
    uint64_t c0 = tsc_now();
    uint64_t need = (uint64_t)hpet_ticks_per_sec / 10ull;
    if (need < 10ull) need = 10ull;
    while ((*reg(HPET_REG_COUNTER) - raw0) < need) ;
    uint64_t c1 = tsc_now();
    uint64_t raw1 = *reg(HPET_REG_COUNTER);
    uint64_t dt = udiv64((raw1 - raw0) * (uint64_t)hpet_period_fs, 1000000ull);
    if (dt < 1000000ull) return 0;
    uint64_t cyc = c1 - c0;
    uint64_t cpu = udiv64(cyc * 1000ull, dt);   /* cycles per microsecond */
    if (cpu < 1 || cpu > 100000000ull) return 0;
    tsc_per_us = (uint32_t)cpu;
    tsc_ok_flag = 1;
    return 1;
}

int tsc_ready(void) { return tsc_ok_flag; }
int tsc_invariant(void) { return tsc_inv_flag; }

uint32_t tsc_cycles_to_us10(uint64_t cycles) {
    if (!tsc_ok_flag || !tsc_per_us) return 0;
    uint64_t v = udiv64(cycles * 10ull, (uint64_t)tsc_per_us);
    if (v > 0xFFFFFFFFull) v = 0xFFFFFFFFull;
    return (uint32_t)v;
}

uint32_t tsc_ms_between(uint64_t c0, uint64_t c1) {
    if (!tsc_ok_flag || !tsc_per_us || c1 <= c0) return 0;
    uint64_t us = udiv64(c1 - c0, (uint64_t)tsc_per_us);
    return (uint32_t)udiv64(us, 1000ull);
}
