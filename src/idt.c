/* idt.c - interrupt/exception front end.
 *
 * Every vector lands in idt.s, which builds a frame_t and calls
 * idt_dispatch().  The dispatcher routes:
 *
 *   0..31    CPU exceptions  -> user faults kill the process, kernel
 *                              faults print a symbolized dump and halt
 *   32..47   hardware IRQs   -> PIT drives the scheduler, others are EOI'd
 *   0x80     system calls    -> syscall_dispatch (ring 3 CE API)
 *
 * The return value is the frame to resume: normally the one passed in,
 * but the scheduler returns another task's frame to switch to.
 */

#include <stdint.h>
#include "vga.h"
#include "idt.h"
#include "driver.h"
#include "ksym.h"
#include "proc.h"
#include "syscall.h"
#include "gfx.h"
#include "cde.h"
#include "io.h"
#include "mouse.h"
#include "bsod.h"

/* 32-bit interrupt gate descriptor */
typedef struct {
    uint16_t off_low;
    uint16_t selector;
    uint8_t  zero;
    uint8_t  flags;          /* P=1, DPL, 32-bit interrupt gate */
    uint16_t off_high;
} __attribute__((packed)) idt_entry_t;

static idt_entry_t idt[256];

static struct {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed)) idt_reg;

/* exported from idt.s */
extern void *isr_stub_table[256];

static void set_gate(int n, void *handler, uint8_t dpl) {
    uint32_t addr = (uint32_t)handler;
    idt[n].off_low  = (uint16_t)(addr & 0xFFFFu);
    idt[n].selector = 0x08;            /* kernel code selector in our GDT */
    idt[n].zero     = 0;
    idt[n].flags    = (uint8_t)(0x8E | ((dpl & 3) << 5));
    idt[n].off_high = (uint16_t)(addr >> 16);
}


static const char *ex_name(int v) {
    switch (v) {
    case 0:  return "DIVIDE BY ZERO";
    case 1:  return "DEBUG TRAP";
    case 2:  return "NMI";
    case 3:  return "BREAKPOINT";
    case 4:  return "OVERFLOW";
    case 5:  return "BOUND RANGE";
    case 6:  return "INVALID OPCODE";
    case 7:  return "COPROCESSOR NOT AVAILABLE";
    case 8:  return "DOUBLE FAULT";
    case 9:  return "COPROCESSOR SEGMENT OVERRUN";
    case 10: return "INVALID TSS";
    case 11: return "SEGMENT NOT PRESENT";
    case 12: return "STACK SEGMENT FAULT";
    case 13: return "GENERAL PROTECTION FAULT";
    case 14: return "PAGE FAULT";
    case 16: return "COPROCESSOR ERROR";
    default: return "UNKNOWN EXCEPTION";
    }
}

/* Mirror the fault report to COM1: when the crash happens in graphics mode
 * (or takes the machine down with it) the VGA text page may never be seen
 * again, but the serial log survives. */
static void ser(const char *t) {
    while (*t) {
        for (int spin = 0; spin < 100000; spin++)
            if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*t++);
    }
}
static void ser_hex(uint32_t v) {
    static const char *h = "0123456789abcdef";
    char b[11]; b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) b[2 + i] = h[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    ser(b);
}
static void ser_dec(uint32_t v) {
    char b[12]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) { char c[2]; c[0] = b[--n]; c[1] = 0; ser(c); }
}

static frame_t *exception_dispatch(frame_t *f) {
    /* Phase 3b-2: a write to a copy-on-write page is routine, not a fault.
     * Handle it before the diagnostic channel so normal forks stay quiet;
     * a real fault still falls through to the dump below. */
    if (f->vector == 14 && (f->cs & 3) == 3) {
        uint32_t cow_cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cow_cr2));
        if (proc_handle_cow_fault(cow_cr2, f->err)) return f;
    }
    ser("\n[exc] vec=");   ser_dec(f->vector);
    ser(" err=");           ser_hex(f->err);
    ser(" eip=");           ser_hex(f->eip);
    ser(" cs=");            ser_hex(f->cs);
    if (f->vector == 14) {
        uint32_t cr2;
        __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        ser(" cr2=");       ser_hex(cr2);
    }
    ser(" eax=");           ser_hex(f->eax);
    ser(" ebx=");           ser_hex(f->ebx);
    ser("\n");
    /* If a graphics app is on screen the console is invisible: put the
     * text mode back before printing anything, otherwise the fault report
     * is painted into a plane nobody is scanning out. */
    if (cde_is_active()) cde_exit();          /* also restores text mode */
    else if (gfx_active()) gfx_restore_text();

    /* A fault raised while running ring-3 code (or by the kernel on behalf
     * of a process, e.g. a bad pointer handed to a syscall) kills only that
     * process: the page tables guarantee it cannot have corrupted anyone
     * else, so the shell just sees an exit status. */
    if ((f->cs & 3) == 3 || proc_current_pid() > 0) {
        /* Phase 3: distinguish a stack-overflow hit on the unmapped guard
         * page from an ordinary wild pointer.  Both kill the process, but
         * the diagnostic must name the real cause. */
        if (f->vector == 14) {
            uint32_t cr2;
            __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
            if (proc_is_guard_fault(cr2)) {
                ser("[exc] STACK OVERFLOW (guard page) pid=");
                {
                    uint32_t pid = (uint32_t)proc_current_pid();
                    ser_dec(pid);
                }
                ser("\n");
                return proc_kill_current(f, "STACK OVERFLOW", f->err);
            }
        }
        return proc_kill_current(f, ex_name((int)f->vector), f->err);
    }

    /* Kernel mode fault: paint the blue screen.  bsod_fault() mirrors
     * everything to COM1 and never returns. */
    {
        uint32_t cr2 = 0;
        if (f->vector == 14)
            __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
        bsod_fault(f->vector, f->err, f->eip, f->cs, cr2,
                   f->eax, f->ebx, f->ecx, f->edx,
                   ex_name((int)f->vector));
    }
    /* unreachable */
    for (;;) { __asm__ volatile ("cli; hlt"); }
}

static frame_t *irq_dispatch(frame_t *f) {
    int irq = (int)f->vector - 32;
    if (irq == 0) {
        outb(0x20, 0x20);              /* EOI before scheduling */
        return proc_tick(f);
    }
    if (irq == 12) {
        /* Drain the 8042 before the EOI: the controller deasserts IRQ12 as
         * soon as its output buffer is empty, and leaving bytes behind just
         * re-enters the handler forever. */
        mouse_irq();
    }
    if (irq >= 8) outb(0xA0, 0x20);    /* slave */
    outb(0x20, 0x20);                  /* master */

    /* Phase 9d: tell any driver that claimed this line.  Runs after the EOI
     * so a driver polling later still sees the count even if the line fires
     * again immediately. */
    driver_irq_notify(irq);
    return f;
}

frame_t *idt_dispatch(frame_t *f) {
    if (f->vector < 32)                return exception_dispatch(f);
    if (f->vector == 0x80)             return syscall_dispatch(f);
    if (f->vector >= 32 && f->vector < 48) return irq_dispatch(f);
    return f;
}

void idt_init(void) {
    for (int n = 0; n < 256; n++) {
        idt[n].off_low = 0; idt[n].selector = 0; idt[n].zero = 0;
        idt[n].flags = 0; idt[n].off_high = 0;
    }
    for (int n = 0; n < 256; n++) {
        set_gate(n, isr_stub_table[n], 0);
    }
    idt_reg.limit = (uint16_t)(sizeof(idt) - 1);
    idt_reg.base = (uint32_t)&idt[0];
    __asm__ volatile ("lidt %0" : : "m"(idt_reg));
}

void idt_enable_syscall_gate(void) {
    set_gate(0x80, isr_stub_table[0x80], 3);
}

/* Load the same IDT on an application processor.  Each CPU has its own
 * IDTR, and after INIT it points at address 0 with limit 0 -- the first
 * exception there would triple-fault the machine. */
void idt_reload(void) {
    __asm__ volatile ("lidt %0" : : "m"(idt_reg));
}
