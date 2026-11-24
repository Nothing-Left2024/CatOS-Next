#ifndef KEYBOARD_H
#define KEYBOARD_H

#include <stdint.h>

#define KB_BUF 256

/* Special keys returned by kb_getkey (all > 0xFF so they never collide
 * with ASCII).  Used by the nano-style editor. */
#define KB_UP      0x100
#define KB_DOWN    0x101
#define KB_LEFT    0x102
#define KB_RIGHT   0x103
#define KB_HOME    0x104
#define KB_END     0x105
#define KB_DEL     0x106
#define KB_INS     0x107
#define KB_PGUP    0x108
#define KB_PGDN    0x109
#define KB_F1      0x110
#define KB_F2      0x111
#define KB_F3      0x112
#define KB_F4      0x113
#define KB_F5      0x114
#define KB_F6      0x115
#define KB_F7      0x116
#define KB_F8      0x117
#define KB_F9      0x118
#define KB_F10     0x119
#define KB_F11     0x11A
#define KB_F12     0x11B

void kb_init(void);
/* Blocking: returns one key as either an ASCII code (0..255, Ctrl+letter
 * comes back as ^A..^Z i.e. 0x01..0x1A) or one of the KB_* special codes. */
int  kb_getkey(void);
/* Non-blocking: decoded key if a keyboard scancode is pending, else 0.
 * Mouse bytes are left untouched for the PS/2 mouse driver. */
int  kb_peekkey(void);
/* Current Alt state, sampled by the GUI so Alt+letter can open a menu the
 * way it does on Windows.  Ctrl/Shift are folded into the key code itself. */
int  kb_alt(void);
/* Line mode used by the shell: echoes input, returns 1 on Enter with the
 * line copied into buf (NUL-terminated, max len-1 chars). */
int  kb_readline(char *buf, int len);

/* Push a raw scancode into the keyboard queue.  Used by the mouse driver,
 * which is the other reader of the shared 8042 output buffer: instead of
 * leaving (or dropping) keyboard bytes it hands them here, so typing and
 * mouse movement no longer starve each other. */
void kb_push_scancode(uint8_t sc);

#endif
