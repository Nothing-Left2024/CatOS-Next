#include "keyboard.h"
#include "mouse.h"
#include "io.h"
#include "vga.h"

/* US QWERTY scancode set 1 (make codes, unshifted / shifted) */
static const char sc_unshift[128] = {
    0,  27, '1','2','3','4','5','6','7','8','9','0','-','=','\b','\t',
    'q','w','e','r','t','y','u','i','o','p','[',']','\n', 0,
    'a','s','d','f','g','h','j','k','l',';','\'','`', 0, '\\',
    'z','x','c','v','b','n','m',',','.','/', 0, '*', 0, ' ',
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0
};
static const char sc_shift[128] = {
    0,  27, '!','@','#','$','%','^','&','*','(',')','_','+','\b','\t',
    'Q','W','E','R','T','Y','U','I','O','P','{','}','\n', 0,
    'A','S','D','F','G','H','J','K','L',':','"','~', 0, '|',
    'Z','X','C','V','B','N','M','<','>','?', 0, '*', 0, ' ',
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0
};

static char line[KB_BUF];
static int  line_pos = 0;
static int  shift = 0, caps = 0, ctrl = 0, alt = 0;
static int  got_e0 = 0;          /* an 0xE0 prefix was just seen */

/* command history for the shell line editor (Up/Down recall) */
#define KB_HIST 8
static char hist[KB_HIST][KB_BUF];
static int  hist_n = 0;
static int  hist_i = 0;

/* Raw scancodes routed here by the mouse driver.  The 8042 has a single
 * output buffer shared by the keyboard and the auxiliary (mouse) device:
 * whichever driver polls first must not swallow the other's bytes, and a
 * held-down arrow key (typematic repeat) must not stop the mouse driver
 * from draining its packets.  mouse_poll() therefore pushes keyboard bytes
 * here instead of leaving them in the controller. */
#define KBQ_MAX 32
static uint8_t kbq[KBQ_MAX];
static int kbq_head, kbq_tail, kbq_count;

void kb_push_scancode(uint8_t sc) {
    uint32_t fl = irq_save();              /* may run inside IRQ12 */
    if (kbq_count < KBQ_MAX) {             /* full: drop, never block */
        kbq[kbq_tail] = sc;
        kbq_tail = (kbq_tail + 1) % KBQ_MAX;
        kbq_count++;
    }
    irq_restore(fl);
}

/* -1 when the queue is empty */
static int kbq_pop(void) {
    uint32_t fl = irq_save();
    int v = -1;
    if (kbq_count > 0) {
        v = kbq[kbq_head];
        kbq_head = (kbq_head + 1) % KBQ_MAX;
        kbq_count--;
    }
    irq_restore(fl);
    return v;
}

void kb_init(void) {
    line_pos = 0;
    shift = 0; caps = 0; ctrl = 0; alt = 0; got_e0 = 0;
    kbq_head = kbq_tail = kbq_count = 0;
    /* Flush any pending data */
    while (inb(0x64) & 1) inb(0x60);
}

/* Map scancode to a (possibly special) key value; called with modifiers
 * already handled. Returns 0 for keys to ignore. */
static int sc_to_key(uint8_t sc) {
    switch (sc) {
    case 0x48: return KB_UP;
    case 0x50: return KB_DOWN;
    case 0x4B: return KB_LEFT;
    case 0x4D: return KB_RIGHT;
    case 0x47: return KB_HOME;
    case 0x4F: return KB_END;
    case 0x53: return KB_DEL;
    case 0x52: return KB_INS;
    case 0x49: return KB_PGUP;
    case 0x51: return KB_PGDN;
    case 0x3B: return KB_F1;
    case 0x3C: return KB_F2;
    case 0x3D: return KB_F3;
    case 0x3E: return KB_F4;
    case 0x3F: return KB_F5;
    case 0x40: return KB_F6;
    case 0x41: return KB_F7;
    case 0x42: return KB_F8;
    case 0x43: return KB_F9;
    case 0x44: return KB_F10;
    case 0x57: return KB_F11;
    case 0x58: return KB_F12;
    default:   return 0;
    }
}

/* Decode one scancode using the shared modifier state.  Returns 0 when the
 * byte was a modifier / break / prefix and produced no key. */
static int kb_decode(uint8_t sc) {
    if (got_e0) {
        got_e0 = 0;
        if (sc == 0x38) { alt = 1; return 0; }   /* right Alt down */
        if (sc == 0xB8) { alt = 0; return 0; }   /* right Alt up   */
        if (sc & 0x80) return 0;           /* E0 break codes: ignore */
        if (sc == 0x1D) return 0;          /* right ctrl: ignore */
        return sc_to_key(sc);
    }
    if (sc == 0xE0) { got_e0 = 1; return 0; }

    /* modifier keys */
    if (sc == 0x38) { alt = 1; return 0; }     /* left Alt down */
    if (sc == 0xB8) { alt = 0; return 0; }     /* left Alt up   */
    if (sc == 0x2A || sc == 0x36) { shift = 1; return 0; }
    if (sc == 0xAA || sc == 0xB6) { shift = 0; return 0; }
    if (sc == 0x1D) { ctrl = 1; return 0; }
    if (sc == 0x9D) { ctrl = 0; return 0; }
    if (sc == 0x3A) { caps = !caps; return 0; }
    if (sc & 0x80) return 0;               /* plain break codes: ignore */

    /* cursor / function keys */
    int k = sc_to_key(sc);
    if (k) return k;
    if (sc == 0x0E) return '\b';
    if (sc == 0x1C) return '\n';

    char c = (sc < 128) ? (shift ? sc_shift[sc] : sc_unshift[sc]) : 0;
    if (c == 0) return 0;

    if (ctrl) {
        if (c >= 'a' && c <= 'z') return c - 'a' + 1;  /* ^A..^Z */
        if (c >= 'A' && c <= 'Z') return c - 'A' + 1;
        return 0;                                        /* other ctrl: ignore */
    }
    if (c >= 'a' && c <= 'z') {
        int want_upper = shift ^ caps;
        if (want_upper) c -= 32;
    }
    return c;
}

int kb_alt(void) { return alt; }

/* Non-blocking: returns a decoded key immediately, or 0 when no keyboard
 * scancode is pending.  Aux (mouse) bytes are left for the mouse driver. */
int kb_peekkey(void) {
    for (int guard = 0; guard < 8; guard++) {
        int sc = kbq_pop();
        if (sc < 0) break;                 /* queue drained */
        int k = kb_decode((uint8_t)sc);
        if (k) return k;
    }
    int st = inb(0x64);
    if (!(st & 1)) return 0;
    if (st & 0x20) return 0;               /* mouse byte: do not consume */
    return kb_decode((uint8_t)inb(0x60));
}

int kb_getkey(void) {
    for (;;) {
        int sc = kbq_pop();
        if (sc >= 0) {
            int k = kb_decode((uint8_t)sc);
            if (k) return k;
            continue;
        }
        int st = inb(0x64);
        if (!(st & 1)) continue;           /* wait for scancode */
        if (st & 0x20) {                   /* mouse byte: hand it to the */
            uint32_t fl = irq_save();      /* mouse driver atomically */
            uint8_t mb = (uint8_t)inb(0x60);
            mouse_push_byte(mb);
            irq_restore(fl);
            continue;
        }
        uint8_t b = (uint8_t)inb(0x60);
        int k = kb_decode(b);
        if (k) return k;
    }
}

/* replace the visible line with `s` (backspace over what is there) */
static void line_show(const char *s) {
    while (line_pos > 0) { line_pos--; vga_putc('\b'); }
    while (*s && line_pos < KB_BUF - 1) {
        line[line_pos++] = *s++;
        vga_putc(line[line_pos - 1]);
    }
    line[line_pos] = 0;
}

static int line_eq(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static void hist_push(const char *s) {
    if (!*s) return;
    if (hist_n > 0 && line_eq(hist[(hist_n - 1) % KB_HIST], s)) return;
    int i = 0;
    while (s[i] && i < KB_BUF - 1) { hist[hist_n % KB_HIST][i] = s[i]; i++; }
    hist[hist_n % KB_HIST][i] = 0;
    hist_n++;
}

int kb_readline(char *buf, int len) {
    hist_i = hist_n;                            /* start at the newest entry */
    while (1) {
        int k = kb_getkey();

        if (k == '\n') {                        /* Enter */
            int n = line_pos;
            if (n >= len) n = len - 1;
            for (int i = 0; i < n; i++) buf[i] = line[i];
            buf[n] = 0;
            vga_putc('\n');
            hist_push(buf);
            line_pos = 0;
            line[0] = 0;
            return 1;
        }
        if (k == KB_UP) {                       /* previous command */
            int lowest = hist_n > KB_HIST ? hist_n - KB_HIST : 0;
            if (hist_i > lowest) {
                hist_i--;
                line_show(hist[hist_i % KB_HIST]);
            }
            continue;
        }
        if (k == KB_DOWN) {                     /* next / back to empty */
            if (hist_i < hist_n) {
                hist_i++;
                line_show(hist_i < hist_n ? hist[hist_i % KB_HIST] : "");
            }
            continue;
        }
        if (k == '\b') {                        /* Backspace */
            if (line_pos > 0) {
                line_pos--;
                vga_putc('\b');
            }
            continue;
        }
        if (k == KB_DEL) {                      /* Delete: same as backspace here */
            if (line_pos > 0) {
                line_pos--;
                vga_putc(' '); vga_putc('\b');
            }
            continue;
        }
        if (k >= 32 && k < 256) {               /* printable char */
            if (line_pos < KB_BUF - 1 && line_pos < len - 1) {
                line[line_pos++] = (char)k;
                vga_putc((char)k);
            }
        }
        /* arrow / function keys: ignored in line mode */
    }
}
