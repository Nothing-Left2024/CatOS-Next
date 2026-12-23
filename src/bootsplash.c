/* bootsplash.c - text-mode startup screen with a progress bar. */
#include "bootsplash.h"
#include "vga.h"
#include "bootorigin.h"
#include "io.h"

#define SP_TOP     3
#define BAR_X      12
#define BAR_Y      15
#define BAR_W      40

static int sp_last = -1;

/* CatOS in CP437 block letters (5 rows, 40 columns). */
static const char *logo[5] = {
    "  ####   ##   #####  ####   #### ",
    " ##  ##  ##     ##  ##  ## ##    ",
    " ##      ##     ##  ##  ## ####  ",
    " ##  ##  ##     ##  ##  ## ##    ",
    "  ####   ##     ##   ####  ####  ",
};

/* The splash runs before the PIT is programmed, so it cannot sleep on ticks.
 * A calibrated pause loop gives the bar a visible rhythm instead of having
 * the whole thing flash by in one frame. */
static void spin_pause(uint32_t n) {
    for (volatile uint32_t i = 0; i < n; i++)
        __asm__ volatile ("pause");
}

static void put_dec_at(int x, int y, int v, int width) {
    char b[8];
    int n = 0;
    if (v == 0) b[n++] = '0';
    while (v > 0) { b[n++] = (char)('0' + v % 10); v /= 10; }
    /* right-align in `width` cells, padded with spaces */
    for (int i = 0; i < width; i++) {
        int src = width - 1 - i;
        char c = (src < n) ? b[src] : ' ';
        vga_putc_at((uint8_t)(x + i), (uint8_t)y, c);
    }
}

void bootsplash_init(void) {
    vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    vga_clear();
    vga_set_cursor(0, 24);

    vga_set_color(VGA_LIGHT_CYAN, VGA_BLACK);
    for (int i = 0; i < 5; i++) vga_write_at(20, (uint8_t)(SP_TOP + i), logo[i]);

    vga_set_color(VGA_WHITE, VGA_BLACK);
    vga_write_at(17, (uint8_t)(SP_TOP + 7), "CatOS - a small modern hobby OS");

    vga_set_color(VGA_DARK_GREY, VGA_BLACK);
    vga_write_at(9, (uint8_t)(SP_TOP + 8), "x86 32-bit | FAT32 | CDE desktop | COW fork");

    /* Where did we come from?  Disk boots use our own stage1/stage2, the ISO
     * uses GRUB; saying which one this is removes all guesswork. */
    vga_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
    vga_write_at(22, (uint8_t)(SP_TOP + 9), "boot: ");
    vga_write_at(28, (uint8_t)(SP_TOP + 9), boot_origin());

    vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    vga_write_at(BAR_X - 1, BAR_Y, "[");
    for (int i = 0; i < BAR_W; i++) vga_putc_at((uint8_t)(BAR_X + i), BAR_Y, ' ');
    vga_putc_at((uint8_t)(BAR_X + BAR_W), BAR_Y, ']');

    sp_last = -1;
    bootsplash_step(0, "starting");
    spin_pause(6000000);         /* hold the logo: this is a "look at me" screen */
}

void bootsplash_step(int pct, const char *what) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pct == sp_last) return;
    sp_last = pct;

    /* Mirror progress to COM1 so headless/serial harnesses can pinpoint a
     * boot hang instead of guessing from the last VGA frame. */
    {
        static const char d[] = "0123456789";
        char c1 = d[(pct / 10) % 10], c2 = d[pct % 10];
        const char *p = "[boot] ";
        while (*p) { for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break; outb(0x3F8, (uint8_t)*p++); }
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)c1);
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)c2);
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, ' ');
        if (what) while (*what) { for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break; outb(0x3F8, (uint8_t)*what++); }
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, '\n');
    }

    int fill = pct * BAR_W / 100;
    vga_set_color(VGA_LIGHT_GREEN, VGA_BLACK);
    for (int i = 0; i < BAR_W; i++)
        vga_putc_at((uint8_t)(BAR_X + i), BAR_Y, (char)(i < fill ? 0xDB : 0xB0));

    vga_set_color(VGA_WHITE, VGA_BLACK);
    put_dec_at(BAR_X + BAR_W + 3, BAR_Y, pct, 3);
    vga_putc_at((uint8_t)(BAR_X + BAR_W + 6), BAR_Y, '%');

    if (what && *what) {
        vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
        /* clear the line first so a shorter label leaves no leftovers */
        for (int i = 0; i < 56; i++) vga_putc_at((uint8_t)(BAR_X - 1 + i), BAR_Y + 2, ' ');
        vga_set_color(VGA_LIGHT_CYAN, VGA_BLACK);
        vga_write_at(BAR_X - 1, (uint8_t)(BAR_Y + 2), what);
    }
    vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    /* Deliberately paced: a boot progress bar that finishes instantly tells
     * the user nothing.  ~0.3 s per step, plus a longer hold at 100%. */
    /* Measured on QEMU: ~8M pause iterations per second, so this is about
     * half a second per step and one extra second at 100% -- a bar the user
     * can actually watch fill up. */
    spin_pause(pct >= 100 ? 8000000u : 4000000u);
}

void bootsplash_done(void) {
    vga_set_color(VGA_LIGHT_GREY, VGA_BLACK);
    vga_clear();
    vga_set_cursor(0, 0);
}
