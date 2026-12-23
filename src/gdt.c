/* gdt.c - flat GDT + TSS for ring-3 execution.
 *
 * The GDT is installed before the IDT: every interrupt gate must name a
 * code selector that exists in the new table.  gdt_init() also performs a
 * far jump so CS is reloaded from the new descriptor (a plain mov to CS
 * is not encodable).
 */

#include "gdt.h"

typedef struct {
    uint16_t limit_lo;
    uint16_t base_lo;
    uint8_t  base_mid;
    uint8_t  access;
    uint8_t  gran;
    uint8_t  base_hi;
} __attribute__((packed)) gdt_ent_t;

typedef struct {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed)) gdtr_t;

typedef struct {
    uint32_t prev_tss;
    uint32_t esp0;
    uint32_t ss0;
    uint32_t esp1, ss1, esp2, ss2;
    uint32_t cr3, eip, eflags;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t es, cs, ss, ds, fs, gs;
    uint32_t ldt;
    uint16_t trap;
    uint16_t iomap_base;
} __attribute__((packed)) tss_t;

static gdt_ent_t gdt[10];
static gdtr_t    gdtr;
static tss_t     tss;

/* defined in gdt.s */
extern void gdt_flush(gdtr_t *g);
extern void tss_flush(void);

static void set_entry(int i, uint32_t base, uint32_t limit,
                      uint8_t access, uint8_t gran) {
    gdt[i].base_lo  = (uint16_t)(base & 0xFFFF);
    gdt[i].base_mid = (uint8_t)((base >> 16) & 0xFF);
    gdt[i].base_hi  = (uint8_t)((base >> 24) & 0xFF);
    gdt[i].limit_lo = (uint16_t)(limit & 0xFFFF);
    gdt[i].gran     = (uint8_t)(((limit >> 16) & 0x0F) | (gran & 0xF0));
    gdt[i].access   = access;
}

void gdt_init(void) {
    set_entry(0, 0, 0, 0, 0);                       /* null */
    set_entry(1, 0, 0x000FFFFF, 0x9A, 0xCF);        /* 0x08 kernel code */
    set_entry(2, 0, 0x000FFFFF, 0x92, 0xCF);        /* 0x10 kernel data */
    set_entry(3, 0, 0x000FFFFF, 0xFA, 0xCF);        /* 0x18 user code   */
    set_entry(4, 0, 0x000FFFFF, 0xF2, 0xCF);        /* 0x20 user data   */

    /* TSS: no I/O bitmap (iomap_base = sizeof(tss)), so user code cannot
     * touch any port -- in/out raise #GP and the process is killed. */
    for (uint32_t i = 0; i < sizeof(tss); i++) ((uint8_t *)&tss)[i] = 0;
    tss.ss0 = KERNEL_DS;
    tss.esp0 = 0;                                   /* set per task */
    tss.iomap_base = (uint16_t)sizeof(tss);
    set_entry(5, (uint32_t)&tss, sizeof(tss) - 1, 0x89, 0x00);

    /* Long-mode descriptors (used only by the ELF64 / QQ compatibility
     * layer; the resident kernel stays 32-bit protected mode).
     *   0x30 = 64-bit kernel code: access 0x9A (P|DPL0|S|code|R), gran 0x20 (L=1).
     *   0x38 = 64-bit kernel data: access 0x92, gran 0x00 (base/limit ignored).
     *   0x40 = 64-bit user code:   access 0xFA (P|DPL3|S|code|R), gran 0x20 (L=1).
     *   0x48 = 64-bit user data:   access 0xF2 (P|DPL3|S|data|RW), gran 0x00. */
    set_entry(6, 0, 0, 0x9A, 0x20);
    set_entry(7, 0, 0, 0x92, 0x00);
    set_entry(8, 0, 0, 0xFA, 0x20);
    set_entry(9, 0, 0, 0xF2, 0x00);

    gdtr.limit = (uint16_t)(sizeof(gdt) - 1);
    gdtr.base  = (uint32_t)&gdt[0];
    gdt_flush(&gdtr);
    tss_flush();
}

void gdt_set_kernel_stack(uint32_t esp0) { tss.esp0 = esp0; }
uint32_t gdt_kernel_stack(void) { return tss.esp0; }
