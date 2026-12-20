#ifndef PERCPU_H
#define PERCPU_H

#include <stdint.h>

/* N2.1: per-CPU state.
 *
 * The BSP keeps the UP scheduler in proc.c (current/slice/tick globals).
 * Every CPU nevertheless gets its own record here: LAPIC timer ticks,
 * interrupt/IPI counters and the runnable flag.  this_cpu() resolves the
 * calling CPU by reading its LAPIC ID, which avoids relying on MSR GS_BASE
 * being available on every emulated CPU.  When the LAPIC is not mapped yet
 * it falls back to CPU 0 so early boot code is safe. */

#define PERCPU_MAX_CPUS 8

typedef struct cpu_local {
    uint32_t self;                 /* &cpus[index] */
    uint32_t index;                /* 0 = BSP */
    uint32_t apic_id;
    volatile uint32_t online;
    volatile uint32_t ticks;       /* 10 ms scheduler ticks seen by this CPU */
    volatile uint32_t timer_div;   /* 1000 Hz LAPIC IRQs per 10 ms tick */
    volatile uint32_t ipi_resched;
    volatile uint32_t ipi_tlb;
    volatile uint32_t need_resched;
    volatile uint32_t irq_count;
    volatile uint32_t stage;       /* diagnostic progress: 0..4 */
    int      current_pid;
} cpu_local_t;

extern cpu_local_t cpus[PERCPU_MAX_CPUS];

void         percpu_init(void);
cpu_local_t *this_cpu(void);

#endif
