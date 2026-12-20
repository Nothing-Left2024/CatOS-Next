#ifndef IOAPIC_H
#define IOAPIC_H

/* N1.4: IOAPIC redirection table.
 *
 * Default QEMU/VMware base 0xFEC00000.  Every IRQ is routed to the BSP with
 * vector 0x20+irq and initially masked; subsystems unmask the lines they
 * actually handle (mouse_init unmasks IRQ12).  When init succeeds the
 * 8259 PIC is masked and interrupt EOI goes through the local APIC. */
#include <stdint.h>

int  ioapic_init(void);
int  ioapic_active(void);
void ioapic_unmask(int irq);
void ioapic_mask(int irq);
int  ioapic_dest(int irq);
int  ioapic_version(void);

#endif
