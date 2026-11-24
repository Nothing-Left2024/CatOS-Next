#ifndef VGA_H
#define VGA_H

#include <stdint.h>

enum vga_color {
    VGA_BLACK = 0, VGA_BLUE = 1, VGA_GREEN = 2, VGA_CYAN = 3,
    VGA_RED = 4, VGA_MAGENTA = 5, VGA_BROWN = 6, VGA_LIGHT_GREY = 7,
    VGA_DARK_GREY = 8, VGA_LIGHT_BLUE = 9, VGA_LIGHT_GREEN = 10,
    VGA_LIGHT_CYAN = 11, VGA_LIGHT_RED = 12, VGA_LIGHT_MAGENTA = 13,
    VGA_YELLOW = 14, VGA_WHITE = 15
};

void vga_init(void);
void vga_clear(void);
void vga_putc(char c);
void vga_write(const char *s);
void vga_set_color(uint8_t fg, uint8_t bg);
void vga_set_fg(uint8_t fg);
uint8_t vga_get_fg(void);
void vga_move_cursor(void);

/* absolute cursor / raw cell writes (used by the nano-style editor) */
void vga_set_cursor(uint8_t x, uint8_t y);
void vga_putc_at(uint8_t x, uint8_t y, char c);
void vga_write_at(uint8_t x, uint8_t y, const char *s);

/* Raw text cell (character + attribute).  Full-screen programs use these to
 * diff the frame they want against what the card is already displaying and
 * touch only the cells that changed -- writing the whole screen on every
 * keystroke makes the display flash, because VGA memory is scanned out
 * while it is being written. */
uint16_t vga_get_cell(int x, int y);
void     vga_put_cell(int x, int y, uint16_t cell);

/* ---- output pager (shell) ------------------------------------------
 * While a paginated section is open, vga_putc() counts newlines and stops
 * on the last screen row with a "-- More --" prompt.  Enter/Space shows the
 * next page, q (or Esc / Ctrl-C) drops the rest of the command's output.
 * The pager is off by default: boot messages, apps and the editor are
 * unaffected. */
void vga_page_begin(void);
void vga_page_end(void);
int  vga_page_aborted(void);     /* 1 after the user pressed q */

/* ---- console-output capture (GUI terminal) -------------------------
 * While capture is active vga_putc() appends text to the caller's buffer
 * instead of writing 0xB8000, and the pager is disabled -- a nested shell
 * command must never block on kb_getkey() while the GUI is running. */
void vga_capture_begin(char *buf, int max);
int  vga_capture_end(void);      /* returns the number of bytes captured */

#endif
