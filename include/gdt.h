#ifndef GDT_H
#define GDT_H

#include <stdint.h>

/* CatOS descriptor tables.
 *
 * GRUB leaves us with its own GDT, which has no user segments and no TSS.
 * ring 3 needs both: user code/data at DPL=3, and a TSS so the CPU knows
 * which kernel stack to switch to on an interrupt from ring 3.
 *
 * Selectors (byte offsets into the GDT):
 *   0x08 kernel code  0x10 kernel data
 *   0x1B user code    0x23 user data   (0x18/0x20 | RPL 3)
 *   0x28 TSS
 */

#define KERNEL_CS 0x08
#define KERNEL_DS 0x10
#define USER_CS   0x1B
#define USER_DS   0x23
#define TSS_SEL   0x28

void gdt_init(void);

/* Update TSS.esp0 before switching to a task: the CPU loads it when an
 * interrupt or syscall brings control back to ring 0. */
void gdt_set_kernel_stack(uint32_t esp0);

uint32_t gdt_kernel_stack(void);

#endif
