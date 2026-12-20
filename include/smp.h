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

#endif
