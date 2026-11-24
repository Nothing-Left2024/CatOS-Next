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

#endif
