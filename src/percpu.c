/* percpu.c - per-CPU state + this_cpu() lookup (N2.1). */
#include "percpu.h"
#include "smp.h"

cpu_local_t cpus[PERCPU_MAX_CPUS];

void percpu_init(void) {
    for (int i = 0; i < PERCPU_MAX_CPUS; i++) {
        cpus[i].self = (uint32_t)&cpus[i];
        cpus[i].index = (uint32_t)i;
        cpus[i].apic_id = 0;
        cpus[i].online = 0;
        cpus[i].ticks = 0;
        cpus[i].timer_div = 0;
        cpus[i].ipi_resched = 0;
        cpus[i].ipi_tlb = 0;
        cpus[i].need_resched = 0;
        cpus[i].irq_count = 0;
        cpus[i].stage = 0;
        cpus[i].current_pid = 0;
    }
    cpus[0].online = 1;
    cpus[0].index = 0;
    /* lapic_read_reg returns 0 while the LAPIC is still unmapped; the BSP
     * APIC id is corrected again by smp_init() after mapping. */
    cpus[0].apic_id = lapic_read_reg(0x20) >> 24;
}

cpu_local_t *this_cpu(void) {
    uint32_t id = lapic_read_reg(0x20) >> 24;
    for (int i = 0; i < PERCPU_MAX_CPUS; i++)
        if (cpus[i].online && cpus[i].apic_id == id) return &cpus[i];
    return &cpus[0];
}
