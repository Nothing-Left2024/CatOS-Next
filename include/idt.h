#ifndef IDT_H
#define IDT_H

#include <stdint.h>

/* Saved-register frame handed to the C dispatcher (see idt.s stack
 * layout).  Memory order low -> high is:
 *   es, ds, edi..eax, vector, err, eip, cs, eflags [, useresp, ss]
 * The last two only exist when the CPU came from ring 3. */
typedef struct {
    uint32_t es, ds;
    uint32_t edi, esi, ebp, esp_org, ebx, edx, ecx, eax;
    uint32_t vector;
    uint32_t err;
    uint32_t eip, cs, eflags;
    uint32_t useresp, ss;
} __attribute__((packed)) frame_t;

/* Install a minimal protected-mode interrupt descriptor table so that CPU
 * exceptions (division by zero, undefined opcode, general protection,
 * stack fault, page fault, double fault, ...) are caught and reported on
 * screen instead of escalating to a triple fault that silently halts the
 * VM / closes the emulator window. */
void idt_init(void);

/* Allow int 0x80 to be issued from ring 3. */
void idt_enable_syscall_gate(void);

/* Load the existing IDT on another CPU (used by the AP bring-up code). */
void idt_reload(void);

/* N1.6: per-IRQ ISR timing/DPC counters for the `irqstat` command. */
void idt_irq_stat_get(int irq, uint32_t *count, uint32_t *avg_us10,
                      uint32_t *dpc_runs);

#endif
