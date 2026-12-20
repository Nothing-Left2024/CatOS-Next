/* smp.c - minimal symmetric multiprocessing for CatOS.
 *
 * What this does
 * --------------
 *  1. checks CPUID for a local APIC and enables it through IA32_APIC_BASE
 *  2. finds the other processors: the MP configuration table when the
 *     firmware provides one (QEMU's i440fx does), otherwise by probing
 *     APIC ids 0..7 with INIT/SIPI
 *  3. copies the real-mode trampoline (boot/smp_tramp.s) to 0x8000 and
 *     patches in the entry point, the kernel page directory, the stack
 *     area and the slot counter
 *  4. sends INIT - 10 ms - SIPI - 200 us - SIPI to every AP
 *  5. each AP lands in smp_ap_entry(): private 16 KiB stack, kernel CR3,
 *     the kernel IDT and an endless pause/count loop
 *
 * What this deliberately does NOT do
 * ----------------------------------
 * The APs never touch the heap, the VGA console, the process table or the
 * scheduler.  Those are all single-threaded globals in this kernel, so the
 * safe minimal SMP milestone is "the APs are alive and executing kernel
 * code"; load balancing would need locks everywhere first.
 */
#include "smp.h"
#include "io.h"
#include "paging.h"
#include "idt.h"
#include "time.h"
#include "percpu.h"
#include "proc.h"
#include <stdint.h>

#define MAX_CPUS       8
#define AP_STACK_SIZE  16384u
#define AP_STACK_SLOTS 16              /* headroom if more APs answer than expected */

#define TRAMP_ADDR     0x8000u
#define TRAMP_ENTRY    0xF0            /* patch offsets inside the blob */
#define TRAMP_CR3      0xF4
#define TRAMP_COUNTER  0xF8
#define TRAMP_STACK    0xFC

#define LAPIC_SVR        0x0F0
#define LAPIC_ICR_LO     0x300
#define LAPIC_ICR_HI     0x310
#define LAPIC_EOI        0x0B0
#define LAPIC_LVT_TIMER  0x320
#define LAPIC_TIMER_INIT 0x380
#define LAPIC_TIMER_CUR  0x390
#define LAPIC_TDCR       0x3E0
#define IRQ_TIMER_VEC    0x20

/* N1.3: LAPIC timer state.  The scheduler tick stays at 100 Hz (10 timer
 * interrupts per proc_tick) so all existing PROC_SLICE / proc_ticks callers
 * keep their 10 ms semantics while the hardware timer runs at 1000 Hz. */
static int      lapic_timer_on;
static uint32_t lapic_timer_rate;
static volatile uint32_t lapic_timer_init_count;
static volatile uint32_t lapic_timer_go;

#define AP_JOB_SLOTS 4
typedef struct {
    volatile int state;              /* 0 free, 1 queued, 2 running, 3 done */
    void (*fn)(void *);
    void *arg;
} ap_job_t;
static ap_job_t ap_jobs[MAX_CPUS][AP_JOB_SLOTS];

static volatile uint32_t tlb_ack_count;
static volatile uint32_t tlb_shoot_gen;

static void lapic_wait_icr(void);
static void lapic_send(uint8_t apicid, uint32_t icr_low);
static void smp_ap_run_jobs(int idx);

#define MSR_APIC_BASE  0x1Bu

/* trampoline blob: assembled to a flat image at 0x8000 by build.sh */
extern const uint8_t smp_tramp_blob[];
extern const uint8_t smp_tramp_blob_end[];

static volatile uint32_t *lapic;
static int      ncpu = 1;
static uint8_t  apic_ids[MAX_CPUS];
static volatile int      ap_online;
static volatile uint32_t ap_slot_counter;

/* every AP gets its own 16 KiB stack out of this array */
static uint8_t ap_stacks[AP_STACK_SLOTS * AP_STACK_SIZE] __attribute__((aligned(16)));

/* ------------------------------------------------------------------ */
/* tiny helpers                                                       */
/* ------------------------------------------------------------------ */

static void smemcpy(void *d, const void *s, uint32_t n) {
    uint8_t *dd = (uint8_t *)d;
    const uint8_t *ss = (const uint8_t *)s;
    while (n--) *dd++ = *ss++;
}

static inline void atomic_inc(volatile int *p) {
    __asm__ volatile ("lock incl %0" : "+m"(*p));
}

static void cpuid(uint32_t leaf, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d) {
    __asm__ volatile ("cpuid" : "=a"(*a), "=b"(*b), "=c"(*c), "=d"(*d)
                              : "a"(leaf), "c"(0));
}

static uint64_t rdmsr(uint32_t msr) {
    uint32_t lo, hi;
    __asm__ volatile ("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32) | lo;
}
static void wrmsr(uint32_t msr, uint64_t v) {
    __asm__ volatile ("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

/* ~ms milliseconds from the 8254 channel-0 counter (1.193 MHz) */
static void delay_ms(int ms) {
    for (int i = 0; i < ms; i++) {
        outb(0x43, 0x00);
        uint16_t prev = (uint16_t)(inb(0x40) | (inb(0x40) << 8));
        uint32_t acc = 0;
        while (acc < 1193u) {
            outb(0x43, 0x00);
            uint16_t cur = (uint16_t)(inb(0x40) | (inb(0x40) << 8));
            acc += (uint16_t)(prev - cur);
            prev = cur;
        }
    }
}

static uint32_t lapic_read(uint32_t reg) { return lapic[reg / 4]; }
static void lapic_write(uint32_t reg, uint32_t v) { lapic[reg / 4] = v; }

uint32_t lapic_read_reg(uint32_t reg) { return lapic ? lapic_read(reg) : 0; }
void lapic_write_reg(uint32_t reg, uint32_t v) { if (lapic) lapic_write(reg, v); }
void lapic_eoi(void) { if (lapic) lapic_write(LAPIC_EOI, 0); }

/* local unsigned 64/64 division (no libgcc in the kernel) */
static uint64_t udiv64_s(uint64_t n, uint64_t d) {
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

int lapic_timer_active(void) { return lapic_timer_on; }
uint32_t lapic_timer_hz(void) { return lapic_timer_on ? lapic_timer_rate : 0; }
uint32_t timer_irq_hz(void) { return lapic_timer_on ? lapic_timer_rate : 100u; }
const char *timer_name(void) { return lapic_timer_on ? "APIC timer" : "PIT"; }

int lapic_timer_start(uint32_t hz) {
    if (!lapic || hz < 10u) return 0;

    /* measure the bus clock with divide-by-16 against the HPET */
    lapic_write(LAPIC_TDCR, 0x03u);              /* div 16 */
    lapic_write(LAPIC_LVT_TIMER, 0x10000u);      /* masked, one-shot */
    lapic_write(LAPIC_TIMER_INIT, 0xFFFFFFFFu);
    uint64_t t0 = time_ns();
    while (time_ns() - t0 < 20000000ull) ;        /* 20 ms */
    uint64_t dt = time_ns() - t0;
    uint32_t cur = lapic_read(LAPIC_TIMER_CUR);
    lapic_write(LAPIC_TIMER_INIT, 0);
    if (dt < 1000000ull) return 0;
    uint32_t elapsed = 0xFFFFFFFFu - cur;
    if (elapsed < 16u) return 0;
    uint64_t ticks_per_sec = udiv64_s((uint64_t)elapsed * 1000000000ull, dt);
    if (ticks_per_sec < 1000ull || ticks_per_sec > 1000000000ull) return 0;
    uint64_t init = udiv64_s(ticks_per_sec, hz);
    if (init == 0 || init > 0xFFFFFFFFull) return 0;

    lapic_write(LAPIC_TDCR, 0x03u);
    lapic_write(LAPIC_LVT_TIMER, 0x20000u | IRQ_TIMER_VEC);  /* periodic */
    lapic_write(LAPIC_TIMER_INIT, (uint32_t)init);
    lapic_timer_rate = hz;
    lapic_timer_on = 1;
    lapic_timer_init_count = (uint32_t)init;

    /* N2: publish the calibrated reload value and wake every AP so it can
     * program its own LAPIC timer (each core needs its own tick source). */
    __asm__ volatile ("" ::: "memory");
    lapic_timer_go = 1;
    for (int i = 1; i < MAX_CPUS; i++) {
        if (!cpus[i].online) continue;
        lapic_send((uint8_t)cpus[i].apic_id, IPI_RESCHED_VEC | 0x4000u);
    }

    /* Mask the PIT IRQ0 on the 8259: two clocks would double proc_ticks. */
    outb(0x21, (uint8_t)(inb(0x21) | 0x01u));
    return 1;
}

/* COM1 diagnostics: help boot problems on hardware we cannot inspect. */
static void s_com1(const char *s) {
    while (*s) {
        for (int i = 0; i < 100000; i++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*s++);
    }
}
static void s_num(uint32_t v) {
    char b[11]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) { char c = b[--n]; for (int i = 0; i < 100000; i++) if (inb(0x3F8 + 5) & 0x20) break; outb(0x3F8, (uint8_t)c); }
}
static void s_hex(uint32_t v) {
    const char *h = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) {
        char c = h[(v >> i) & 0xF];
        for (int k = 0; k < 100000; k++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)c);
    }
}

/* ------------------------------------------------------------------ */
/* MP configuration table                                             */
/* ------------------------------------------------------------------ */

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Search the BIOS area for the "_MP_" floating pointer.  Returns the
 * physical address of the configuration table or 0. */
static uint32_t mp_config_table(void) {
    for (uint32_t a = 0xF0000; a < 0x100000; a += 16) {
        const uint8_t *p = (const uint8_t *)a;
        if (p[0] != '_' || p[1] != 'M' || p[2] != 'P' || p[3] != '_') continue;
        uint8_t sum = 0;
        for (int i = 0; i < 16; i++) sum = (uint8_t)(sum + p[i]);
        if (sum != 0) continue;
        uint32_t cfg = rd32(p + 4);
        if (!cfg) continue;
        const uint8_t *c = (const uint8_t *)cfg;
        if (c[0] != 'P' || c[1] != 'C' || c[2] != 'M' || c[3] != 'P') continue;
        return cfg;
    }
    return 0;
}

/* Fill apic_ids[] with the enabled processors.  Returns the count, or 0
 * when no usable MP table exists. */
static int mp_collect_cpus(void) {
    uint32_t cfg = mp_config_table();
    if (!cfg) return 0;
    const uint8_t *c = (const uint8_t *)cfg;
    uint16_t count = (uint16_t)(c[0x22] | (c[0x23] << 8));
    uint32_t off = 0x2C;
    int found = 0, bsp_seen = 0;

    for (int i = 0; i < count; i++) {
        uint8_t type = c[off];
        uint32_t len;
        if (type == 0) {                       /* processor */
            uint8_t apicid = c[off + 1];
            uint8_t flags  = c[off + 3];
            len = 20;
            if ((flags & 0x01) && found < MAX_CPUS) {     /* enabled */
                apic_ids[found++] = apicid;
                if (flags & 0x02) bsp_seen = 1;           /* this is the BSP */
            }
        } else if (type == 1 || type == 2 || type == 3 || type == 4) {
            len = 8;
        } else {
            break;                             /* unknown entry: stop */
        }
        off += len;
        if (off >= 0x10000u) break;             /* malformed table guard */
    }
    (void)bsp_seen;
    return found;
}

/* ------------------------------------------------------------------ */
/* AP startup                                                         */
/* ------------------------------------------------------------------ */

/* Runs on the AP: kernel CR3 is already loaded and the stack is private.
 * It must never return (there is nothing to return to). */
static void smp_ap_run_jobs(int idx) {
    if (idx <= 0 || idx >= MAX_CPUS) return;
    for (int j = 0; j < AP_JOB_SLOTS; j++) {
        if (ap_jobs[idx][j].state != 1) continue;
        ap_jobs[idx][j].state = 2;
        __asm__ volatile ("" ::: "memory");
        void (*fn)(void *) = ap_jobs[idx][j].fn;
        void *arg = ap_jobs[idx][j].arg;
        if (fn) fn(arg);
        __asm__ volatile ("" ::: "memory");
        ap_jobs[idx][j].state = 3;
    }
}

void smp_ap_entry(int slot) {
    idt_reload();
    int idx = (slot >= 0 && slot + 1 < MAX_CPUS) ? slot + 1 : (MAX_CPUS - 1);
    cpus[idx].self = (uint32_t)&cpus[idx];
    cpus[idx].index = (uint32_t)idx;
    /* Enable this core's own local APIC (the BSP's MSR write is per-core) */
    uint64_t base = rdmsr(MSR_APIC_BASE);
    wrmsr(MSR_APIC_BASE, (base & ~0xFFFu) | 0x800u);
    lapic_write(LAPIC_SVR, 0x1FF);      /* enable + spurious vector 0xFF */
    cpus[idx].apic_id = lapic_read(0x20) >> 24;
    cpus[idx].online = 1;
    cpus[idx].stage = 1;
    atomic_inc(&ap_online);

    /* Wait for the BSP to publish the calibrated reload count, then give
     * this AP its own 1000 Hz LAPIC timer.  Interrupts stay enabled from
     * here on (an AP starts with IF=0 after INIT); re-enabling them around
     * every hlt would leave the STI-shadow window on the wrong side of the
     * halt and the timer IRQ was never sampled. */
    __asm__ volatile ("sti" ::: "memory");
    while (!(lapic_timer_go && lapic_timer_init_count))
        __asm__ volatile ("hlt" ::: "memory");
    cpus[idx].stage = 2;
    uint32_t reload = lapic_timer_init_count;
    lapic_write(LAPIC_TDCR, 0x03u);
    lapic_write(LAPIC_LVT_TIMER, 0x20000u | IRQ_TIMER_VEC);
    lapic_write(LAPIC_TIMER_INIT, reload);
    cpus[idx].stage = 3;

    for (;;) {
        cpus[idx].stage = 4;
        smp_ap_run_jobs(idx);
        __asm__ volatile ("hlt" ::: "memory");
    }
}

static void lapic_wait_icr(void) {
    /* delivery status = bit 12 of ICR low; bounded so a dead APIC cannot
     * hang the boot */
    for (int i = 0; i < 100000; i++)
        if (!(lapic_read(LAPIC_ICR_LO) & (1u << 12))) return;
}

static void lapic_send(uint8_t apicid, uint32_t icr_low) {
    lapic_write(LAPIC_ICR_HI, (uint32_t)apicid << 24);
    lapic_write(LAPIC_ICR_LO, icr_low);
    lapic_wait_icr();
}

static void start_ap(uint8_t apicid) {
    lapic_send(apicid, 0x00004500u);      /* INIT, level assert */
    delay_ms(10);
    lapic_send(apicid, 0x00000608u);      /* SIPI, vector 8 -> 0x8000 */
    delay_ms(1);
    lapic_send(apicid, 0x00000608u);      /* second SIPI per the spec */
}

/* ------------------------------------------------------------------ */
/* public entry                                                       */
/* ------------------------------------------------------------------ */

int smp_init(void) {
    uint32_t a, b, c, d;

    cpuid(0, &a, &b, &c, &d);
    if (a < 1) return 1;                  /* no CPUID leaf 1: no APIC info */

    cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 9))) return 1;       /* no local APIC */

    uint64_t base = rdmsr(MSR_APIC_BASE);
    uint32_t lapic_phys = (uint32_t)(base & 0xFFFFF000u);
    if (!lapic_phys) lapic_phys = 0xFEE00000u;
    wrmsr(MSR_APIC_BASE, (base & ~0xFFFu) | 0x800u);   /* global enable */

    if (paging_map_mmio(lapic_phys, 0x1000) != 0) {
        s_com1("[smp] lapic map failed\n");
        return 1;
    }
    lapic = (volatile uint32_t *)lapic_phys;
    lapic_write(LAPIC_SVR, 0x1FF);        /* enable + spurious vector 0xFF */

    uint32_t bsp = lapic_read(0x20) >> 24;
    percpu_init();
    cpus[0].apic_id = bsp;
    cpus[0].online = 1;
    s_com1("[smp] lapic="); s_hex(lapic_phys);
    s_com1(" bsp="); s_num(bsp); s_com1("\n");

    int have_table = mp_collect_cpus();
    s_com1("[smp] mp table cpus="); s_num((uint32_t)(have_table < 0 ? 0 : have_table)); s_com1("\n");
    /* QEMU 11 still ships an MP table but it only lists the BSP, and plenty
     * of firmware have none at all.  Whenever the table cannot tell us about
     * a second processor, fall back to probing APIC ids with INIT/SIPI:
     * INIT to an unused id is simply ignored by the hardware. */
    if (have_table <= 1) have_table = 0;
    if (have_table == 0) {
        apic_ids[0] = (uint8_t)bsp;
        ncpu = 1;
    } else {
        ncpu = have_table;
    }

    /* copy and patch the trampoline */
    uint32_t blob = (uint32_t)(smp_tramp_blob_end - smp_tramp_blob);
    if (blob == 0 || blob > 0x200) return ncpu;
    smemcpy((void *)TRAMP_ADDR, smp_tramp_blob, blob);
    *(volatile uint32_t *)(TRAMP_ADDR + TRAMP_ENTRY)   = (uint32_t)&smp_ap_entry;
    *(volatile uint32_t *)(TRAMP_ADDR + TRAMP_CR3)     = paging_kernel_pd();
    *(volatile uint32_t *)(TRAMP_ADDR + TRAMP_COUNTER) = (uint32_t)&ap_slot_counter;
    *(volatile uint32_t *)(TRAMP_ADDR + TRAMP_STACK)   =
        (uint32_t)(ap_stacks + AP_STACK_SLOTS * AP_STACK_SIZE);

    if (have_table > 0) {
        for (int i = 0; i < ncpu; i++)
            if (apic_ids[i] != (uint8_t)bsp) start_ap(apic_ids[i]);
    } else {
        /* No MP table: probe.  INIT to an unused id is ignored by the
         * hardware, so this is safe and finds the APs on QEMU too. */
        for (int id = 0; id < 8; id++) {
            if (id == (int)bsp) continue;
            start_ap((uint8_t)id);
        }
    }

    /* give the APs a moment to reach smp_ap_entry() */
    for (int i = 0; i < 300 && ap_online < (have_table > 0 ? ncpu - 1 : 7); i++)
        delay_ms(1);

    if (have_table <= 0) ncpu = 1 + ap_online;
    s_com1("[smp] online="); s_num((uint32_t)ap_online);
    s_com1(" ncpu="); s_num((uint32_t)ncpu); s_com1("\n");
    return ncpu;
}

int smp_cpu_count(void) { return ncpu; }
int smp_online(void) { return ap_online; }

uint32_t smp_ap_ticks(int i) {
    if (i < 0 || i + 1 >= MAX_CPUS) return 0;
    return cpus[i + 1].ticks;
}

/* ---- N2: IPIs, per-CPU job queue, TLB shootdown ------------------- */

void smp_handle_ipi(int vector) {
    cpu_local_t *c = this_cpu();
    if (vector == (int)IPI_RESCHED_VEC) {
        c->ipi_resched++;
        c->need_resched = 1;
    } else if (vector == (int)IPI_TLB_VEC) {
        uint32_t cr3;
        __asm__ volatile ("mov %%cr3, %0" : "=r"(cr3) :: "memory");
        __asm__ volatile ("mov %0, %%cr3" :: "r"(cr3) : "memory");
        c->ipi_tlb++;
        __asm__ volatile ("lock incl %0" : "+m"(tlb_ack_count) :: "memory");
    }
    /* Fixed IPIs also occupy an LAPIC in-service bit.  Without EOI vector
     * 0xF0 stays in service and blocks every lower-priority vector (the
     * LAPIC timer at 0x20 never got delivered). */
    lapic_eoi();
}

int smp_send_ipi(int cpu, int vector) {
    if (cpu < 0 || cpu >= MAX_CPUS || !cpus[cpu].online) return -1;
    lapic_send((uint8_t)cpus[cpu].apic_id,
               ((uint32_t)vector & 0xFFu) | 0x4000u);
    return 0;
}

int smp_run_job(int cpu, void (*fn)(void *), void *arg) {
    if (cpu <= 0 || cpu >= MAX_CPUS || !cpus[cpu].online || !fn) return -1;
    for (int j = 0; j < AP_JOB_SLOTS; j++) {
        if (ap_jobs[cpu][j].state != 0) continue;
        ap_jobs[cpu][j].fn = fn;
        ap_jobs[cpu][j].arg = arg;
        __asm__ volatile ("" ::: "memory");
        ap_jobs[cpu][j].state = 1;
        __asm__ volatile ("" ::: "memory");
        lapic_send((uint8_t)cpus[cpu].apic_id, IPI_RESCHED_VEC | 0x4000u);
        return j;
    }
    return -2;
}

int smp_job_state(int cpu, int slot) {
    if (cpu < 0 || cpu >= MAX_CPUS || slot < 0 || slot >= AP_JOB_SLOTS)
        return -1;
    return ap_jobs[cpu][slot].state;
}

void smp_tlb_shootdown(uint32_t va) {
    __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory");
    int targets = 0;
    tlb_ack_count = 0;
    tlb_shoot_gen++;
    for (int i = 1; i < MAX_CPUS; i++) {
        if (!cpus[i].online) continue;
        lapic_send((uint8_t)cpus[i].apic_id, IPI_TLB_VEC | 0x4000u);
        targets++;
    }
    if (targets == 0) return;
    uint64_t t0 = time_ns();
    while (tlb_ack_count < (uint32_t)targets &&
           time_ns() - t0 < 50000000ull)
        __asm__ volatile ("pause");
}

uint32_t smp_tlb_ack_count(void) { return tlb_ack_count; }

int smp_cpu_online(int cpu) {
    return (cpu >= 0 && cpu < MAX_CPUS && cpus[cpu].online) ? 1 : 0;
}

uint32_t smp_cpu_ticks(int cpu) {
    if (cpu < 0 || cpu >= MAX_CPUS) return 0;
    if (cpu == 0) return proc_ticks();
    return cpus[cpu].ticks;
}

uint32_t smp_cpu_ipi_resched(int cpu) {
    if (cpu < 0 || cpu >= MAX_CPUS) return 0;
    return cpus[cpu].ipi_resched;
}

uint32_t smp_cpu_stage(int cpu) {
    if (cpu < 0 || cpu >= MAX_CPUS) return 0;
    return cpus[cpu].stage;
}

uint32_t smp_cpu_irq_count(int cpu) {
    if (cpu < 0 || cpu >= MAX_CPUS) return 0;
    return cpus[cpu].irq_count;
}

const char *smp_info(void) {
    static char buf[64];
    int k = 0;
    const char *s = "cpus ";
    while (*s) buf[k++] = *s++;
    buf[k++] = (char)('0' + (ncpu > 9 ? 9 : ncpu));
    s = " online ";
    while (*s) buf[k++] = *s++;
    int on = ap_online;
    buf[k++] = (char)('0' + (on > 9 ? 9 : on));
    buf[k] = 0;
    return buf;
}
