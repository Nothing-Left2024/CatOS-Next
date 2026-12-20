#ifndef SMP_H
#define SMP_H

#include <stdint.h>

/* Minimal SMP bring-up.
 *
 * There is no scheduler per core: the BSP keeps running the whole system
 * and every application processor (AP) enters a private idle loop that
 * only bumps its own counter.  That is enough to prove the APs are really
 * executing kernel code with the kernel address space, without having to
 * make the allocator, the VGA console and the process table re-entrant.
 *
 * smp_init() must run after paging_init() and idt_init().
 */

int  smp_init(void);
int  smp_cpu_count(void);       /* CPUs discovered at boot (>= 1) */
int  smp_online(void);          /* APs that reached smp_ap_entry() */
uint32_t smp_ap_ticks(int i);   /* liveness counter for AP slot i */
const char *smp_info(void);     /* one-line summary for the shell */

/* N1.3: local APIC timer replaces the PIT as the 1000 Hz tick source.
 * lapic_timer_start returns 1 on success; on failure the PIT keeps
 * running at 100 Hz and the scheduler behaves as before. */
int      lapic_timer_start(uint32_t hz);
int      lapic_timer_active(void);
uint32_t lapic_timer_hz(void);
uint32_t timer_irq_hz(void);    /* 1000 when LAPIC timer, else 100 (PIT) */
const char *timer_name(void);

/* Low-level LAPIC access for irq_dispatch (EOI) and diagnostics. */
uint32_t lapic_read_reg(uint32_t reg);
void     lapic_write_reg(uint32_t reg, uint32_t val);
void     lapic_eoi(void);

/* ---- N2: per-CPU timer/IPI/worker path -----------------------------
 * APs run their own LAPIC timer (tick counters advance) and service small
 * kernel jobs queued by the BSP.  Ring-3 processes still run on the BSP:
 * running them on an AP would require every global subsystem to be locked.
 * This is the safely testable half of N2 (per-CPU state, AP scheduler
 * timer, per-CPU run queue, IPI resched, TLB shootdown). */
#define IPI_RESCHED_VEC 0xF0u
#define IPI_TLB_VEC     0xF1u

int      smp_cpu_online(int cpu);       /* index 0..7 (0 = BSP) */
uint32_t smp_cpu_ticks(int cpu);        /* 10 ms ticks seen by that CPU */
uint32_t smp_cpu_ipi_resched(int cpu);
uint32_t smp_cpu_stage(int cpu);
uint32_t smp_cpu_irq_count(int cpu);
int      smp_send_ipi(int cpu, int vector);
/* Queue fn(arg) on CPU `cpu` (1..n); returns slot id >= 0 or < 0.
 * State: 0 free, 1 queued, 2 running, 3 done. */
int      smp_run_job(int cpu, void (*fn)(void *), void *arg);
int      smp_job_state(int cpu, int slot);
void     smp_handle_ipi(int vector);    /* called from idt_dispatch */
void     smp_tlb_shootdown(uint32_t va);
uint32_t smp_tlb_ack_count(void);

#endif
