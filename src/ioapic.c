/* ioapic.c - I/O APIC redirection table (plan N1.4).
 *
 * The 8259 PIC is masked once the IOAPIC is live.  Only the BSP is a
 * routing target for now (destination = BSP APIC id in bits 24..31 of the
 * high redirection word); every line starts masked, and a subsystem such as
 * mouse_init() unmasks the IRQ it services. */
#include "ioapic.h"
#include "paging.h"
#include "io.h"
#include "smp.h"

#define IOAPIC_BASE_DEFAULT 0xFEC00000u
#define IOAPIC_REG_ID       0x00u
#define IOAPIC_REG_VER      0x01u
#define IOAPIC_REG_REDTBL   0x10u

static volatile uint32_t *ioapic;
static int ioapic_on;
static int ioapic_ver;
static int ioapic_dest_id;

static uint32_t io_read(uint32_t reg) {
    ioapic[0] = reg;
    return ioapic[4];                  /* IOWIN at base+0x10 */
}

static void io_write(uint32_t reg, uint32_t val) {
    ioapic[0] = reg;
    ioapic[4] = val;
}

static void route_line(int irq, int masked) {
    uint32_t reg = IOAPIC_REG_REDTBL + (uint32_t)irq * 2u;
    uint32_t lo = (0x20u + (uint32_t)irq) | (masked ? 0x10000u : 0u);
    uint32_t hi = (uint32_t)(ioapic_dest_id & 0xFF) << 24;
    io_write(reg, lo);
    io_write(reg + 1u, hi);
}

int ioapic_init(void) {
    if (ioapic_on) return 1;
    if (paging_enabled() &&
        paging_map_mmio(IOAPIC_BASE_DEFAULT, 4096u) != 0)
        return 0;
    ioapic = (volatile uint32_t *)IOAPIC_BASE_DEFAULT;
    uint32_t ver = io_read(IOAPIC_REG_VER);
    if (ver == 0xFFFFFFFFu || (ver & 0xFFu) == 0xFFu) {
        ioapic = 0;
        return 0;
    }
    ioapic_ver = (int)(ver & 0xFFu);
    int maxredir = (int)((ver >> 16) & 0xFFu) + 1;
    ioapic_dest_id = (int)(lapic_read_reg(0x20) >> 24);   /* BSP APIC id */
    for (int i = 0; i < 16; i++) {
        if (i < maxredir) route_line(i, 1);
        else break;
    }
    ioapic_on = 1;
    /* 8259 off: otherwise the same IRQ is delivered twice. */
    outb(0x21, 0xFF);
    outb(0xA1, 0xFF);
    return 1;
}

int ioapic_active(void) { return ioapic_on; }

void ioapic_unmask(int irq) {
    if (!ioapic_on || irq < 0 || irq > 15) return;
    uint32_t reg = IOAPIC_REG_REDTBL + (uint32_t)irq * 2u;
    uint32_t lo = io_read(reg) & ~0x10000u;
    io_write(reg, lo);
}

void ioapic_mask(int irq) {
    if (!ioapic_on || irq < 0 || irq > 15) return;
    uint32_t reg = IOAPIC_REG_REDTBL + (uint32_t)irq * 2u;
    uint32_t lo = io_read(reg) | 0x10000u;
    io_write(reg, lo);
}

int ioapic_dest(int irq) {
    if (!ioapic_on || irq < 0 || irq > 15) return -1;
    return (int)(io_read(IOAPIC_REG_REDTBL + (uint32_t)irq * 2u + 1u) >> 24);
}

int ioapic_version(void) { return ioapic_ver; }
