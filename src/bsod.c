/* bsod.c - CatOS blue screen of death.
 *
 * A kernel-mode fault (or an explicit kernel_panic()) cannot be recovered
 * from: continuing would only corrupt more state.  Instead of a terse red
 * line that is invisible in graphics mode, paint a full 80x25 blue screen
 * with a STOP code, the fault description, CPU registers (symbolized where
 * possible), a small stack dump and a clear "system halted" footer, then
 * halt forever.  Everything is also mirrored to COM1 for headless QEMU.
 */
#include "bsod.h"
#include "vga.h"
#include "ksym.h"
#include "io.h"
#include "klog.h"
#include <stdint.h>

/* ---- serial mirror (headless debugging) ---------------------------- */
static void ser(const char *s) {
    while (*s) {
        for (int i = 0; i < 100000; i++)
            if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*s++);
    }
}
static void ser_hex(char *b, int cap, uint32_t v) {
    static const char *h = "0123456789abcdef";
    int n = 0;
    b[n++] = '0'; b[n++] = 'x';
    for (int i = 28; i >= 0 && n < cap - 1; i -= 4) b[n++] = h[(v >> i) & 0xF];
    b[n] = 0;
}

/* ---- screen helpers (all draw with the current blue/white colours) -- */
static void line(int y, const char *s) {
    vga_write_at(2, (uint8_t)y, s);
}
static void hline(int y) {
    for (int x = 2; x < 78; x++) vga_putc_at((uint8_t)x, (uint8_t)y, 0xCD); /* double line */
}
static void label_val(int y, const char *label, uint32_t v) {
    char b[32];
    vga_write_at(4, (uint8_t)y, label);
    ser(label);
    ser_hex(b, sizeof(b), v);
    vga_write_at(20, (uint8_t)y, b);
    ser(b); ser("\n");
}

/* Paint the entire text screen blue.  vga_clear() fills every cell with the
 * current fg/bg attribute, so setting the colour first gives a true BSOD. */
static void bsod_background(const char *banner) {
    vga_set_color(VGA_WHITE, VGA_BLUE);
    vga_clear();
    vga_set_cursor(0, 0);

    /* solid white bar across the top two rows */
    for (int y = 0; y < 2; y++)
        for (int x = 0; x < 80; x++)
            vga_putc_at((uint8_t)x, (uint8_t)y, ' ');
    vga_set_color(VGA_BLUE, VGA_WHITE);
    vga_write_at(2, 1, banner);
    vga_set_color(VGA_WHITE, VGA_BLUE);

    hline(3);
    hline(22);
}

static void bsod_footer(void) {
    vga_set_color(VGA_BLUE, VGA_WHITE);
    vga_write_at(2, 23, "  CatOS has been stopped.  The system is halted.  ");
    vga_set_color(VGA_WHITE, VGA_BLUE);
    vga_set_cursor(0, 24);
}

void bsod_fault(uint32_t vector, uint32_t err, uint32_t eip, uint32_t cs,
                uint32_t cr2, uint32_t eax, uint32_t ebx, uint32_t ecx,
                uint32_t edx, const char *name) {
    /* Phase 5: record the panic in the persistent log while the filesystem
     * is still intact, then keep going with the screen dump. */
    klog_add("PANIC", name ? name : "kernel fault");
    klog_save();
    ser("\n[BSOD] *** STOP: ");
    { char hb[12]; ser_hex(hb, sizeof(hb), vector); ser(hb); }
    ser("  "); ser(name); ser("\n");

    bsod_background("  *** STOP: CatOS kernel fault  ***  ");

    int y = 5;
    char b[40];

    /* STOP code line: vector in hex, symbolic exception name */
    vga_write_at(4, (uint8_t)y, "*** STOP: 0x");
    ser("*** STOP: 0x");
    ser_hex(b, sizeof(b), vector);
    vga_write_at(16, (uint8_t)y, b + 2);
    ser(b); ser("  ");
    vga_write_at(26, (uint8_t)y, name);
    ser(name); ser("\n");
    y++;

    line(y++, "A kernel-mode exception occurred. The system has been halted.");
    hline(y++);

    label_val(y++, "Exception:", vector);
    label_val(y++, "Error code:", err);
    if (cr2) label_val(y++, "CR2 (fault addr):", cr2);
    y++;

    /* Put EIP on its own row: ksym_print writes at the live cursor, so move
     * it first to a known column, then continue on the next row. */
    vga_set_cursor(4, (uint8_t)y);
    vga_write("EIP: ");
    ksym_print(eip);                 /* "0x.... <func+0x..>" */
    ser("EIP="); ser_hex(b, sizeof(b), eip); ser(b); ser("\n");
    y++;
    label_val(y++, "EAX:", eax);
    label_val(y++, "EBX:", ebx);
    label_val(y++, "ECX:", ecx);
    label_val(y++, "EDX:", edx);
    label_val(y++, "CS:", cs);

    if (y < 21) hline(y++);
    if (y < 22) {
        line(y++, "Technical information:");
        if (y < 22) line(y, "  EIP points to the instruction that faulted.");
    }

    bsod_footer();
    for (;;) __asm__ volatile ("cli; hlt");
}

void kernel_panic(const char *msg) {
    klog_add("PANIC", msg ? msg : "(null)");
    klog_save();
    ser("\n[BSOD] kernel_panic: "); ser(msg ? msg : "(null)"); ser("\n");
    bsod_background("  *** STOP: CatOS kernel panic  ***  ");
    int y = 6;
    line(y++, "A fatal kernel error occurred. The system has been halted.");
    hline(y++);
    vga_write_at(4, (uint8_t)y, msg ? msg : "(null)");
    y += 2;
    line(y++, "Please report this message and the actions that led to it.");
    bsod_footer();
    for (;;) __asm__ volatile ("cli; hlt");
}
