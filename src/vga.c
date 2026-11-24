#include "vga.h"
#include "io.h"
#include "keyboard.h"

static volatile uint16_t *vga_mem = (uint16_t *)0xB8000;
static uint8_t cursor_x = 0;
static uint8_t cursor_y = 0;
static uint8_t fg = VGA_LIGHT_GREY;
static uint8_t bg = VGA_BLACK;

/* ---- output pager state ------------------------------------------- */
static int pg_on = 0;
static int pg_left = 22;       /* newlines left before the next prompt */
static int pg_abort = 0;       /* user answered q: drop the rest */
static int pg_busy = 0;        /* the prompt itself must not recurse */

/* console-output capture: while cap_buf != 0 all console writes go into
 * this buffer.  The GUI terminal uses it to run real shell commands while
 * mode 13h owns the display. */
static char *cap_buf = 0;
static int   cap_max = 0, cap_len = 0;

void vga_capture_begin(char *buf, int max) {
    cap_buf = buf; cap_max = max; cap_len = 0;
    if (cap_buf && cap_max > 0) cap_buf[0] = 0;
}

int vga_capture_end(void) {
    int n = cap_len;
    if (cap_buf && cap_max > 0)
        cap_buf[(n < cap_max) ? n : cap_max - 1] = 0;
    cap_buf = 0; cap_max = 0;
    return n;
}

static inline uint16_t vga_entry(char c) {
    return (uint16_t)(unsigned char)c | ((uint16_t)(bg & 0x0F) << 12) | ((uint16_t)(fg & 0x0F) << 8);
}

static void move_cursor_hw(void) {
    uint16_t pos = cursor_y * 80 + cursor_x;
    outb(0x3D4, 14); outb(0x3D5, pos >> 8);
    outb(0x3D4, 15); outb(0x3D5, pos & 0xFF);
}

void vga_init(void) {
    cursor_x = 0; cursor_y = 0;
    vga_clear();
}

static void clear_prompt_row(void) {
    for (int x = 0; x < 80; x++)
        vga_mem[24 * 80 + x] = vga_entry(' ');
}

/* Stop on the last row and wait for a key.  Enter/Space scrolls to a fresh
 * page (clearing keeps every page readable; a 25-row console cannot show
 * the old page and a full new one at the same time), q drops the rest. */
static void pager_prompt(void) {
    pg_busy = 1;

    uint8_t sf = fg, sb = bg;
    fg = VGA_YELLOW; bg = VGA_BLUE;
    clear_prompt_row();
    vga_write_at(0, 24, " -- More --   any key: next page    q: quit ");
    vga_set_cursor(0, 24);

    int k = kb_getkey();

    bg = sb; fg = sf;
    clear_prompt_row();

    pg_busy = 0;
    if (k == 'q' || k == 'Q' || k == 27 || k == 3) {
        pg_abort = 1;
        return;
    }
    vga_clear();                 /* row 0, blank page */
    pg_left = 22;
}

void vga_page_begin(void) {
    if (cap_buf) return;           /* pager would block on kb_getkey() */
    pg_on = 1;
    pg_abort = 0;
    pg_busy = 0;
    pg_left = 22 - (int)cursor_y;
    if (pg_left < 4) pg_left = 22;   /* command started at the bottom */
}

void vga_page_end(void) {
    if (cap_buf) return;
    pg_on = 0;
    if (pg_abort) {
        pg_abort = 0;
        clear_prompt_row();
        vga_set_cursor(0, 24);
        vga_set_fg(VGA_YELLOW);
        vga_write("[output truncated]\n");
        vga_set_fg(VGA_LIGHT_GREY);
    }
}

int vga_page_aborted(void) { return cap_buf ? 0 : pg_abort; }

void vga_clear(void) {
    if (cap_buf) {                /* a nested "clear" clears the capture */
        cap_len = 0;
        if (cap_max > 0) cap_buf[0] = 0;
        return;
    }
    for (int y = 0; y < 25; y++)
        for (int x = 0; x < 80; x++)
            vga_mem[y * 80 + x] = vga_entry(' ');
    cursor_x = 0; cursor_y = 0;
    move_cursor_hw();
}

static void scroll(void) {
    if (cursor_y < 25) return;
    for (int y = 1; y < 25; y++)
        for (int x = 0; x < 80; x++)
            vga_mem[(y - 1) * 80 + x] = vga_mem[y * 80 + x];
    for (int x = 0; x < 80; x++)
        vga_mem[24 * 80 + x] = vga_entry(' ');
    cursor_y = 24;
}

void vga_putc(char c) {
    if (cap_buf) {
        /* Keep printable text and newlines; drop cursor-control escapes.
         * Never touch the hardware: mode 13h is using 0xA0000 and the
         * text framebuffer is not mapped for display at that moment. */
        if (c == '\n' || (c >= 32 && c <= 126)) {
            if (cap_len < cap_max - 1) {
                cap_buf[cap_len++] = c;
                cap_buf[cap_len] = 0;
            }
        } else if (c == '\t') {
            if (cap_len < cap_max - 1) {
                cap_buf[cap_len++] = ' ';
                cap_buf[cap_len] = 0;
            }
        } else if (c == '\b') {
            if (cap_len > 0) cap_buf[--cap_len] = 0;
        }
        return;
    }
    if (pg_abort) return;          /* q at the --More-- prompt */
    int newline = 0;
    switch (c) {
    case '\n':
        cursor_x = 0; cursor_y++; newline = 1;
        break;
    case '\r':
        cursor_x = 0;
        break;
    case '\b':
        if (cursor_x > 0) {
            cursor_x--;
            vga_mem[cursor_y * 80 + cursor_x] = vga_entry(' ');
        }
        break;
    case '\t':
        cursor_x = (cursor_x + 4) & ~3;
        break;
    default:
        vga_mem[cursor_y * 80 + cursor_x] = vga_entry(c);
        cursor_x++;
        break;
    }
    if (cursor_x >= 80) { cursor_x = 0; cursor_y++; newline = 1; }
    scroll();
    if (pg_on && !pg_busy && newline) {
        if (--pg_left <= 0) pager_prompt();
    }
    move_cursor_hw();
}

void vga_write(const char *s) {
    while (*s) vga_putc(*s++);
}

void vga_set_color(uint8_t f, uint8_t b) { fg = f; bg = b; }
void vga_set_fg(uint8_t f) { fg = f; }
uint8_t vga_get_fg(void) { return fg; }
void vga_move_cursor(void) { move_cursor_hw(); }

void vga_set_cursor(uint8_t x, uint8_t y) {
    cursor_x = x; cursor_y = y;
    move_cursor_hw();
}

void vga_putc_at(uint8_t x, uint8_t y, char c) {
    if (x >= 80 || y >= 25) return;
    vga_mem[y * 80 + x] = vga_entry(c);
}

void vga_write_at(uint8_t x, uint8_t y, const char *s) {
    while (*s && x < 80) { vga_putc_at(x++, y, *s++); }
}

/* Character + attribute in one 16-bit cell.  The editor diffs the frame it
 * wants against the live screen through these two calls, so a keystroke
 * rewrites one or two cells instead of the whole screen (a full repaint
 * made the display flash: VGA memory is scanned out while we write it). */
uint16_t vga_get_cell(int x, int y) {
    if (x < 0 || x >= 80 || y < 0 || y >= 25) return 0;
    return vga_mem[y * 80 + x];
}

void vga_put_cell(int x, int y, uint16_t cell) {
    if (x < 0 || x >= 80 || y < 0 || y >= 25) return;
    vga_mem[y * 80 + x] = cell;
}
