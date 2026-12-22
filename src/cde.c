/* cde.c - CatOS Desktop Environment core (kernel side), v0.11.
 *
 * The CDE core owns the desktop, windows, controls, menus, the mouse cursor
 * and the event queue.  A GUI CE program never pokes the framebuffer or the
 * 8042: it builds its UI through the cde_* calls the CE API exposes and
 * reads events back with cde_poll_event().
 *
 * v0.10 "modern" pass (metrics updated for the compact font):
 *   - the whole UI uses the readable VGA bitmap font and every metric is
 *     derived from it.  The font is now a compact 8x12 CROP of the 8x16 VGA
 *     glyphs (rows 2..13, no resampling): title bar 15 px, menu / status
 *     bars 13 px, buttons 14 px, list rows 12 px.  An 8x8 downsample was
 *     tried first and made lowercase letters unreadable, so strokes are
 *     never merged -- only the blank rows are dropped.  Text is clipped
 *     with ".." instead of running under borders or neighbouring controls;
 *   - window frame: active/inactive caption, minimise / maximise / close
 *     buttons, resize grip, optional menu bar and status bar;
 *   - window-scoped controls: button, label, check box, radio button,
 *     single-line edit with caret, list box with scroll bar, progress bar,
 *     group box;
 *   - keyboard focus (Tab), Enter/Space activation, arrow keys in lists,
 *     editing keys in text fields;
 *   - drop-down menus with separators / disabled / checked items, "&"
 *     accelerators drawn underlined and activated by letter, Alt+letter to
 *     open a menu, arrow keys to move and Enter to choose inside it;
 *   - taskbar with a window button per window and a clock.
 *
 * Display: 320x200 indexed (gfx.c).  Input: IRQ12 mouse + polled keyboard.
 */

#include "cde.h"
#include "gfx.h"
#include "mouse.h"
#include "keyboard.h"
#include "io.h"
#include "mm.h"
#include "rtc.h"
#include "proc.h"


/* ---- layout metrics (compact, tuned for the 8x12 physical UI font,
 * i.e. a 4x6 logical cell on the 640x480 2x desktop) ---- */
#define UI_H          9
#define TITLE_H      12
#define MENU_H       10
#define STATUS_H     10
#define TASKBAR_H    14

#define CAP_BTN       9
#define LIST_ROW     12
#define MENU_ITEM_H  10
#define MENU_SEP_H    4
#define WORK_H       (GFX_H - TASKBAR_H)

/* ---- tiny strings --------------------------------------------------- */

static int c_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

static void c_cpy(char *d, const char *s, int n) {
    if (!d || n <= 0) return;
    int i = 0;
    if (s) for (; i < n - 1 && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

static void c_uint(char *d, int v, int max) {
    char t[12]; int n = 0;
    if (v <= 0) { t[n++] = '0'; }
    while (v > 0 && n < 11) { t[n++] = (char)('0' + v % 10); v /= 10; }
    int i = 0;
    while (n > 0 && i < max - 1) d[i++] = t[--n];
    d[i] = 0;
}

/* clipped text (GFX_GLYPH_W logical px per glyph): truncate with ".." */
static void text_clip(int x, int y, int maxw, uint8_t color, const char *s) {
    if (!s) return;
    int fit = maxw / GFX_GLYPH_W;
    if (fit <= 0) return;
    int n = c_len(s);
    if (n <= fit) { gfx_text(x, y, color, s); return; }
    char b[64];
    int dots = fit >= 4 ? 3 : (fit >= 2 ? 2 : 0);
    int k = fit - dots;
    if (k > 60) k = 60;
    if (k < 0) k = 0;
    for (int i = 0; i < k; i++) b[i] = s[i];
    for (int d = 0; d < dots; d++) b[k++] = '.';
    b[k] = 0;
    gfx_text(x, y, color, b);
}

/* ---- widget model --------------------------------------------------- */

typedef struct {
    int  kind;
    int  id;
    int  win;            /* owning window id, 0 = desktop widget */
    int  x, y, w, h;
    char label[CDE_LABEL_MAX];
    int  tag;
    int  hover;
    int  pressed;
    int  checked;
    int  color;
    int  value;          /* progress 0..100 */
    int  list_n;
    const char *list_items[CDE_LIST_MAX];
    int  list_sel;
    int  scroll_top;
    /* edit box */
    char text[CDE_TEXT_MAX];
    int  text_len;
    int  caret;
    int  maxlen;
    /* layout anchors recorded at creation.  A control created flush with
     * the client's right / bottom border keeps that margin when the window
     * is resized, so a file-manager list -- and the scroll bar computed
     * from its height on every repaint -- follows the window. */
    int  gap_r, gap_b;
    int  follow_r, follow_b;
    int  bottom_row;
    int  guest;          /* created while a guest program was hosted */
    int  fresh;          /* edit box: first typed char replaces the default */
    int  style;          /* CDE_STYLE_* look (terminal paper, ...) */
} cde_widget_t;

static cde_widget_t widgets[CDE_MAX_WIDGETS];
static int          widget_n;
static int          next_id;

/* ---- window model --------------------------------------------------- */

typedef struct {
    int      used;
    int      x, y;
    int      cw, ch;             /* client area */
    uint8_t *buf;
    char     title[32];
    int      tag;
    int      z;
    int      focused;
    int      minimized;
    int      maximized;
    int      rx, ry, rcw, rch;   /* restore rect when maximised */
    /* menu bar */
    char     menubar[64];
    int      menu_n;
    char     menu_t[3][16];
    int      menu_x[3];          /* computed while painting */
    int      open_menu;          /* -1 = closed */
    int      hover_item;
    int      mi_n[3];
    struct {
        char label[26];
        int  tag;
        int  flags;
    } mi[3][12];
    /* status bar */
    char     status[48];
    /* caption button hover flags (painting only) */
    int      hover_close, hover_max, hover_min, hover_grip;
    int      guest;              /* created by a hosted guest program */
} cde_win_t;

static cde_win_t wins[CDE_MAX_WINS];
static int       win_topz = 0;

#define DRAG_NONE   0
#define DRAG_MOVE   1
#define DRAG_RESIZE 2
static int drag_mode = DRAG_NONE;
static int drag_win = -1;
static int drag_dx, drag_dy, drag_cw, drag_ch;

/* ---- event ring ----------------------------------------------------- */

#define EVQ_MAX 48
static cde_event_t evq[EVQ_MAX];
static int ev_head, ev_tail, ev_count;

static void ev_push(const cde_event_t *e) {
    if (ev_count >= EVQ_MAX) return;
    evq[ev_tail] = *e;
    ev_tail = (ev_tail + 1) % EVQ_MAX;
    ev_count++;
}

static int ev_pop(cde_event_t *e) {
    if (ev_count == 0) return 0;
    *e = evq[ev_head];
    ev_head = (ev_head + 1) % EVQ_MAX;
    ev_count--;
    return 1;
}

static void push_simple(int type, int widget, int tag, int x, int y,
                        int buttons, int index) {
    cde_event_t e;
    e.type = type; e.widget = widget; e.tag = tag;
    e.x = x; e.y = y; e.buttons = buttons; e.key = 0; e.index = index;
    ev_push(&e);
}

static void push_resize(int id, int tag, int cw, int ch,
                        int x, int y, int buttons) {
    cde_event_t e;
    e.type = CDE_EVT_WIN_RESIZED; e.widget = id; e.tag = tag;
    e.x = x; e.y = y; e.buttons = buttons;
    e.key = ch; e.index = cw;
    ev_push(&e);
}

/* ---- core state ----------------------------------------------------- */

static int  cde_active = 0;
static int  cde_failed = 0;
static char cde_title[64];
static int  prev_buttons = 0;
static int  press_widget = -1;
static int  focus_widget = 0;
static int  g_hover_widget = 0;
static int  g_hover_taskbtn = -1;
static int  scroll_drag = -1;      /* list id whose scroll bar is being dragged */
static int  last_title_win = -1;   /* double-click on caption -> maximize */
static uint32_t last_title_t;
static int  table_x[CDE_MAX_WINS], table_w[CDE_MAX_WINS];
static int  cur_visible;        /* software cursor is currently saved/visible */
static int  screen_dirty = 1;   /* a full recomposite is required */

/* ---- user preferences (API 2.11) ------------------------------------ */
static int  pref_wheel_lines = 3;       /* rows scrolled per wheel notch */
static int  pref_taskbar_fold = CDE_FOLD_FULL;
static int  pref_desk_color = GFX_CYAN;

/* ---- theme (Phase 19) ------------------------------------------------
 * Window chrome is driven from here instead of hard-coded colours.  A theme
 * only controls the frame: corner radius, caption gradient and whether a
 * drop shadow is drawn.  "classic" reproduces the original Windows 95 look
 * exactly, so switching themes cannot regress the old appearance. */
typedef struct {
    const char *name;
    int      corner;        /* 0 = square corners */
    uint8_t  title_top;     /* caption colour (or gradient start) */
    uint8_t  title_bot;     /* gradient end */
    uint8_t  title_idle;    /* caption colour when unfocused */
    int      gradient;
    int      shadow;
} cde_theme_t;

static const cde_theme_t cde_themes[] = {
    { "classic", 0, GFX_BLUE,     GFX_BLUE,    GFX_GREY,     0, 1 },
    { "modern",  3, GFX_BLUE,     GFX_LCYAN,   GFX_DARKGREY, 1, 1 },
    { "dark",    3, GFX_DARKGREY, GFX_BLACK,   GFX_DARKGREY, 1, 1 },
};
#define CDE_THEME_N ((int)(sizeof(cde_themes) / sizeof(cde_themes[0])))
static int cde_theme;

/* Client buffers may now be larger than the screen (a window is allowed to
 * hang off any edge), but they still have to fit in the kernel heap. */
#define WIN_MAX_BUF (256u * 1024u)
static void win_fit_size(int *cw, int *ch) {
    int w = *cw, h = *ch;
    if (w < 60) w = 60;
    if (h < 28) h = 28;
    if (w > GFX_W * 2) w = GFX_W * 2;
    if (h > WORK_H * 2) h = WORK_H * 2;
    int s = gfx_scale();
    while ((uint32_t)w * h * s * s > WIN_MAX_BUF) {
        if (h > 28 && h >= w) h -= 8;
        else if (w > 60) w -= 8;
        else break;
    }
    *cw = w; *ch = h;
}

static cde_win_t *win_by_id(int id) {
    if (id < 0 || id >= CDE_MAX_WINS) return 0;
    return wins[id].used ? &wins[id] : 0;
}

static int win_fw(const cde_win_t *w) { return w->cw + 2; }
static int win_fh(const cde_win_t *w) {
    return TITLE_H + (w->menu_n ? MENU_H : 0) + w->ch +
           (w->status[0] ? STATUS_H : 0) + 2;
}
static int win_cx(const cde_win_t *w) { return w->x + 1; }
static int win_cy(const cde_win_t *w) {
    return w->y + 1 + TITLE_H + (w->menu_n ? MENU_H : 0);
}
static int win_used(void) {
    int n = 0;
    for (int i = 0; i < CDE_MAX_WINS; i++) if (wins[i].used) n++;
    return n;
}
static int focused_win(void) {
    for (int z = win_topz; z >= 1; z--)
        for (int i = 0; i < CDE_MAX_WINS; i++)
            if (wins[i].used && wins[i].z == z && !wins[i].minimized) return i;
    return -1;
}

/* Give a window's first edit control the keyboard focus when nothing else
 * owns it.  Kept as a helper so every path that changes the active window
 * (click, taskbar restore, close/minimise -> focus_topmost) behaves the same:
 * without this, closing a window left the next terminal highlighted but
 * typing went nowhere until the user clicked its input line.  Edit boxes are
 * preferred over lists because a terminal's output list is created first. */
static void autofocus_edit(int id) {
    if (focus_widget) {
        cde_widget_t *f = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == focus_widget) f = &widgets[i];
        /* a control in another (dead or unfocused) window must not keep it */
        if (!f || !f->kind || (f->win >= 0 && f->win != id)) focus_widget = 0;
    }
    if (focus_widget || id < 0) return;
    for (int pass = 0; pass < 2 && !focus_widget; pass++)
        for (int i = 0; i < widget_n; i++) {
            cde_widget_t *w = &widgets[i];
            if (w->win != id || !w->kind) continue;
            if ((pass == 0) != (w->kind == CDE_W_EDIT)) continue;
            focus_widget = w->id;
            break;
        }
}

/* Move keyboard/window focus to the topmost remaining window (Windows
 * behaviour when the active window is minimised or closed). */
static void focus_topmost(int exclude) {
    int best = -1, bz = -1;
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        if (i == exclude || !wins[i].used || wins[i].minimized) continue;
        if (wins[i].z > bz) { bz = wins[i].z; best = i; }
    }
    for (int i = 0; i < CDE_MAX_WINS; i++)
        wins[i].focused = (i == best);
    autofocus_edit(best);
    screen_dirty = 1;
}

/* ---- widget painting ------------------------------------------------ */

/* ---- hosted (guest) program surfaces --------------------------------
 * A GUI program owns two separate pictures:
 *   guest_fb  - every pixel the program itself draws with gfx_*;
 *   guest_ovl - the chrome CDE paints on its behalf (its buttons, its own
 *               windows).  Unused pixels there hold GUEST_KEY and let the
 *               program frame show through.
 * Keeping them apart is what makes a graphics program visible at all: the
 * compositor used to clear the single surface before repainting the chrome,
 * so a program that draws its scene every frame ended up as a blank grey
 * window with nothing but its buttons. */
#define GUEST_KEY 0xFF                  /* palette index 0..15 only, so safe */

static int      guest_mode;
static int      guest_host = -1;
/* PID of the process that opened the host window (the desktop shell).
 * A hosted program is a different process, but both poll the same CDE
 * state, so input must be routed by PID *and* window focus. */
static int      guest_host_pid;
static int      guest_quit;             /* host window gone: guest must stop */
static int      guest_saved_focus;      /* desktop control focused before the guest */
static uint8_t *guest_fb;               /* program pixels (320x200 surface) */
static uint8_t *guest_ovl;              /* CDE chrome, GUEST_KEY = transparent */
static int      guest_layer_depth;      /* nested chrome painting */

/* Redirect CDE chrome into the overlay while a guest owns the surface. */
static int guest_layer_begin(int is_guest) {
    if (!is_guest || !guest_ovl) return 0;
    if (guest_layer_depth++ == 0) gfx_set_base(guest_ovl, GFX_W, GFX_H);
    return 1;
}
static void guest_layer_end(int on) {
    if (!on) return;
    if (guest_layer_depth > 0) guest_layer_depth--;
    if (guest_layer_depth == 0 && guest_fb) gfx_set_base(guest_fb, GFX_W, GFX_H);
}

static void paint_widget(cde_widget_t *w);
static void win_clamp(cde_win_t *w);

/* point the primitives at the widget's owner (screen for desktop widgets) */
static int widget_begin(cde_widget_t *w) {
    if (w->win >= 0) {
        cde_win_t *win = win_by_id(w->win);
        if (!win) return 0;
        gfx_set_target(win->buf, win->cw, win->ch);
    } else if (w->guest && guest_ovl) {
        /* A hosted program's desktop-level controls are chrome: they go to
         * the keyed overlay so they never overwrite the program's own
         * pixels.  During compose() the layer is already active. */
        if (guest_layer_depth == 0) gfx_set_base(guest_ovl, GFX_W, GFX_H);
    } else {
        gfx_end_target();
    }
    return 1;
}
static void widget_end(cde_widget_t *w) {
    if (w->win >= 0) gfx_end_target();
    else if (w->guest && guest_ovl && guest_fb && guest_layer_depth == 0)
        gfx_set_base(guest_fb, GFX_W, GFX_H);
}

/* flat 1-px border with optional 3D shading */
static void box_rect(int x, int y, int w, int h, uint8_t fill, int raised) {
    gfx_fill_rect(x, y, w, h, fill);
    gfx_rect(x, y, w, h, GFX_BLACK);
    if (raised) {
        gfx_hline(x + 1, y + 1, w - 2, GFX_WHITE);
        gfx_vline(x + 1, y + 1, h - 2, GFX_WHITE);
        gfx_hline(x + 1, y + h - 2, w - 2, GFX_DARKGREY);
        gfx_vline(x + w - 2, y + 1, h - 2, GFX_DARKGREY);
    }
}

static void paint_button(cde_widget_t *w) {
    int fill = w->pressed ? GFX_BLUE : (w->hover ? GFX_LBLUE : GFX_GREY);
    uint8_t tc = w->pressed ? GFX_WHITE : GFX_BLACK;
    box_rect(w->x, w->y, w->w, w->h, fill, 1);
    if (w->pressed) {
        gfx_hline(w->x + 1, w->y + 1, w->w - 2, GFX_BLUE);
    }
    int avail = w->w - 6;
    int fit = avail / GFX_GLYPH_W;
    if (fit < 1) fit = 1;
    int tw = gfx_text_width(w->label);
    if (tw > avail) tw = fit * GFX_GLYPH_W;
    int tx = w->x + (w->w - tw) / 2;
    if (tx < w->x + 2) tx = w->x + 2;
    int ty = w->y + (w->h - GFX_GLYPH_H) / 2;
    text_clip(tx, ty, w->x + w->w - 2 - tx, tc, w->label);
    if (focus_widget == w->id) {
        /* inner focus frame: a dotted underline used to cut through the
         * 12-px glyphs, so the focused control is marked with a frame */
        gfx_rect(w->x + 2, w->y + 2, w->w - 4, w->h - 4,
                 w->pressed ? GFX_WHITE : GFX_BLACK);
    }
}

static int list_rows(const cde_widget_t *w) {
    int r = (w->h - 2) / LIST_ROW;
    return r > 0 ? r : 1;
}
static int list_has_scroll(const cde_widget_t *w) {
    return w->list_n > list_rows(w);
}

/* "catos:/dir$ ls" -> points at "ls".  A terminal row that starts with the
 * shell prompt is drawn in two colours, exactly like the text console. */
static const char *term_prompt_split(const char *s) {
    if (!s) return 0;
    if (s[0] != 'c' || s[1] != 'a' || s[2] != 't' || s[3] != 'o' ||
        s[4] != 's' || s[5] != ':') return 0;
    const char *p = s + 6;
    for (; *p; p++)
        if (p[0] == '$' && p[1] == ' ') return p + 2;
    return 0;
}

/* one list row, honouring the terminal prompt split */
static void list_row_text(int x, int y, int maxw, int term, uint8_t fg,
                          const char *s) {
    const char *rest = term ? term_prompt_split(s) : 0;
    if (!rest) { text_clip(x, y, maxw, fg, s); return; }
    int pn = (int)(rest - s);
    if (pn * GFX_GLYPH_W > maxw - GFX_GLYPH_W) { /* no room for command */
        text_clip(x, y, maxw, GFX_LGREEN, s);
        return;
    }
    char pb[64];
    if (pn > 62) pn = 62;
    for (int i = 0; i < pn; i++) pb[i] = s[i];
    pb[pn] = 0;
    gfx_text(x, y, GFX_LGREEN, pb);
    text_clip(x + pn * GFX_GLYPH_W, y, maxw - pn * GFX_GLYPH_W, fg, rest);
}

/* A 10x10 row icon for file lists.  Directories are marked by a trailing
 * '/' in the item text, which keeps cde_list_items() unchanged for every
 * existing caller. */
static void paint_row_icon(int x, int y, int is_dir) {
    if (is_dir) {
        /* folder: tab plus body, with a darker seam under the tab */
        gfx_fill_rect(x,     y + 3, 14, 10, GFX_YELLOW);
        gfx_fill_rect(x + 1, y + 1,  6,  3, GFX_YELLOW);
        gfx_rect(x,     y + 3, 14, 10, GFX_BLACK);
        gfx_rect(x + 1, y + 1,  6,  3, GFX_BLACK);
        gfx_fill_rect(x, y + 5, 14, 1, GFX_BROWN);
    } else {
        /* document: page with ruled lines and a folded top-right corner */
        gfx_fill_rect(x + 1, y + 1, 11, 13, GFX_WHITE);
        gfx_rect(x + 1, y + 1, 11, 13, GFX_BLACK);
        gfx_pixel(x + 10, y + 1, GFX_BLACK);
        gfx_pixel(x + 11, y + 1, GFX_WHITE);
        gfx_pixel(x + 11, y + 2, GFX_BLACK);
        gfx_pixel(x + 10, y + 2, GFX_BLACK);
        for (int r = 5; r <= 12; r += 2)
            gfx_fill_rect(x + 3, y + r, 7, 1, GFX_GREY);
    }
}

/* A real desktop background: dark blue gradient from the top down to
 * the taskbar.  16 palette entries cannot express this, so it goes
 * through gfx_hline_rgb (raw RGB on 32bpp, quantised on 8bpp). */
static void paint_desktop_bg(void) {
    /* 32bpp gets a real gradient.  8bpp has no intermediate blues in
     * the 16-colour palette, so a gradient quantises into BLUE /
     * DARKGREY / BLACK bands -- plainly ugly on screen.  Use the
     * palette blue steps instead: LBLUE -> BLUE -> BLACK. */
    if (gfx_bpp() == 8) {
        int h3 = WORK_H / 3;
        gfx_fill_rect(0, 0, GFX_W, h3, GFX_LBLUE);
        gfx_fill_rect(0, h3, GFX_W, h3, GFX_BLUE);
        gfx_fill_rect(0, h3 * 2, GFX_W, WORK_H - h3 * 2, GFX_BLACK);
        return;
    }
    for (int y = 0; y < WORK_H; y++) {
        int t = (y * 255) / WORK_H;
        int r = 20 - (t * 14) / 255;
        int g = 49 - (t * 33) / 255;
        int b = 140 - (t * 110) / 255;
        gfx_hline_rgb(0, y, GFX_W,
                      ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b);
    }
}
static void paint_list(cde_widget_t *w) {
    int term = (w->style == CDE_STYLE_TERM);
    uint8_t paper = term ? GFX_BLACK : GFX_WHITE;
    uint8_t ink = term ? GFX_GREY : GFX_BLACK;

    gfx_fill_rect(w->x, w->y, w->w, w->h, paper);
    gfx_rect(w->x, w->y, w->w, w->h, term ? GFX_DARKGREY : GFX_BLACK);

    int rows = list_rows(w);
    int sb = list_has_scroll(w) ? 7 : 0;
    int inner_w = w->w - 2 - sb;

    for (int i = 0; i < rows; i++) {
        int idx = w->scroll_top + i;
        if (idx >= w->list_n) break;
        int ry = w->y + 1 + i * LIST_ROW;
        const char *s = w->list_items[idx];
        int n = 0;
        while (s[n]) n++;
        int is_dir = (n > 0 && s[n - 1] == '/');
        int selected = (idx == w->list_sel);
        if (selected) gfx_fill_rect(w->x + 1, ry, inner_w, LIST_ROW, GFX_BLUE);
        if (!term) paint_row_icon(w->x + 2, ry + 1, is_dir);
        int tx = term ? w->x + 3 : w->x + 19;
        int tw = term ? inner_w - 4 : inner_w - 20;
        if (selected) {
            text_clip(tx, ry + 3, tw, GFX_WHITE, s);
        } else {
            list_row_text(tx, ry + 3, tw, term, ink, s);
        }
    }
    if (w->list_n == 0)
        gfx_text(w->x + 3, w->y + 3, GFX_DARKGREY, "(empty)");

    if (sb) {
        int bx = w->x + w->w - 8;
        int by = w->y + 1;
        int bh = w->h - 2;
        gfx_fill_rect(bx, by, 7, bh, GFX_GREY);
        gfx_vline(bx, by, bh, GFX_DARKGREY);
        /* arrows */
        gfx_fill_rect(bx + 1, by + 1, 5, 7, GFX_WHITE);
        gfx_rect(bx + 1, by + 1, 5, 7, GFX_BLACK);
        for (int i = 0; i < 3; i++)
            gfx_hline(bx + 3 - i + 1, by + 3 + i, 1 + i * 2, GFX_BLACK);
        gfx_fill_rect(bx + 1, by + bh - 8, 5, 7, GFX_WHITE);
        gfx_rect(bx + 1, by + bh - 8, 5, 7, GFX_BLACK);
        for (int i = 0; i < 3; i++)
            gfx_hline(bx + 2 + i, by + bh - 7 + i, 5 - i * 2, GFX_BLACK);
        /* Thumb size AND position are derived from the current control
         * height, so resizing the window immediately rescales the whole
         * scroll bar.  Scroll the thumb inside (track - th), not inside the
         * full track: otherwise a short thumb drifts past the bottom arrow
         * when the list is near its end. */
        int track = bh - 18;
        if (track < 1) track = 1;
        int th = track * rows / (w->list_n > 0 ? w->list_n : 1);
        if (th < 8) th = 8;
        if (th > track) th = track;
        int span = track - th;
        int max_top = w->list_n - rows;
        int ty = by + 9 + ((max_top > 0 && span > 0)
                           ? span * w->scroll_top / max_top : 0);
        if (ty + th > by + bh - 9) ty = by + bh - 9 - th;
        gfx_fill_rect(bx + 1, ty, 5, th, GFX_WHITE);
        gfx_rect(bx + 1, ty, 5, th, GFX_BLACK);
    }
}

static void paint_edit(cde_widget_t *w) {
    if (w->style == CDE_STYLE_TERM) {
        /* terminal input line: black field, green prompt, white text.
         * The prompt lives in label[] (an edit never uses it otherwise). */
        int px = 0;
        gfx_fill_rect(w->x, w->y, w->w, w->h, GFX_DARKGREY);
        gfx_fill_rect(w->x + 1, w->y + 1, w->w - 2, w->h - 2, GFX_BLACK);
        int ty = w->y + (w->h - GFX_GLYPH_H) / 2;
        if (w->label[0]) {
            gfx_text(w->x + 3, ty, GFX_LGREEN, w->label);
            px = gfx_text_width(w->label);
        }
        text_clip(w->x + 3 + px, ty, w->w - 6 - px, GFX_WHITE, w->text);
        if (focus_widget == w->id) {
            int cx = w->x + 3 + px + w->caret * GFX_GLYPH_W;
            if (cx > w->x + w->w - 3) cx = w->x + w->w - 3;
            gfx_vline(cx, w->y + 3, w->h - 6, GFX_LGREEN);
        }
        return;
    }
    gfx_fill_rect(w->x, w->y, w->w, w->h, GFX_GREY);
    gfx_rect(w->x, w->y, w->w, w->h, GFX_BLACK);
    gfx_fill_rect(w->x + 1, w->y + 1, w->w - 2, w->h - 2, GFX_WHITE);
    int ty = w->y + (w->h - GFX_GLYPH_H) / 2;
    text_clip(w->x + 3, ty, w->w - 6, GFX_BLACK, w->text);
    if (focus_widget == w->id) {
        int cx = w->x + 3 + w->caret * GFX_GLYPH_W;
        if (cx > w->x + w->w - 3) cx = w->x + w->w - 3;
        gfx_vline(cx, w->y + 3, w->h - 6, GFX_BLACK);
    }
}

static void paint_check(cde_widget_t *w, int radio) {
    int box = 7;
    int by = w->y + (w->h - box) / 2;
    int bx = w->x;
    uint8_t bg = (w->win >= 0) ? GFX_WHITE : GFX_DARKGREY;
    gfx_fill_rect(w->x, w->y, w->w, w->h, bg);
    if (radio) {
        int r = box / 2;
        int ccx = bx + r, ccy = by + r;
        gfx_fill_circle(ccx, ccy, r, GFX_WHITE);
        gfx_circle(ccx, ccy, r, GFX_BLACK);
        if (w->checked) gfx_fill_circle(ccx, ccy, r - 2, GFX_BLACK);
    } else {
        gfx_fill_rect(bx, by, box, box, GFX_WHITE);
        gfx_rect(bx, by, box, box, GFX_BLACK);
        if (w->checked) {
            gfx_line(bx + 1, by + 3, bx + 3, by + 5, GFX_BLACK);
            gfx_line(bx + 3, by + 5, bx + 6, by + 1, GFX_BLACK);
        }
    }
    text_clip(w->x + 13, w->y + (w->h - GFX_GLYPH_H) / 2, w->w - 13, GFX_BLACK,
              w->label);
}

static void paint_progress(cde_widget_t *w) {
    gfx_fill_rect(w->x, w->y, w->w, w->h, GFX_WHITE);
    int pct = w->value;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int fillw = (w->w - 4) * pct / 100;
    if (fillw > 0) {
        gfx_fill_rect(w->x + 2, w->y + 2, fillw, w->h - 4, GFX_BLUE);
        gfx_hline(w->x + 2, w->y + 2, fillw, GFX_LBLUE);
    }
    gfx_rect(w->x, w->y, w->w, w->h, GFX_BLACK);
}

static void paint_group(cde_widget_t *w) {
    int cap = UI_H;
    gfx_rect(w->x, w->y + cap / 2, w->w, w->h - cap / 2, GFX_DARKGREY);
    int tw = gfx_text_width(w->label) + 8;
    if (tw > w->w - 6) tw = w->w - 6;
    gfx_fill_rect(w->x + 4, w->y, tw, cap, GFX_DARKGREY);
    text_clip(w->x + 6, w->y, tw - 8, GFX_WHITE, w->label);
}

static void paint_widget(cde_widget_t *w) {
    if (!w) return;
    if (w->kind == CDE_W_GROUP) {      /* group boxes draw behind siblings */
        if (widget_begin(w)) { paint_group(w); widget_end(w); }
        return;
    }
    if (!widget_begin(w)) return;
    switch (w->kind) {
    case CDE_W_BUTTON:   paint_button(w); break;
    case CDE_W_LIST:     paint_list(w); break;
    case CDE_W_LABEL:
        text_clip(w->x, w->y + (w->h > GFX_GLYPH_H
                               ? (w->h - GFX_GLYPH_H) / 2 : 0),
                  w->w > 0 ? w->w : GFX_W, (uint8_t)w->color, w->label);
        break;
    case CDE_W_CHECK:    paint_check(w, 0); break;
    case CDE_W_RADIO:    paint_check(w, 1); break;
    case CDE_W_EDIT:     paint_edit(w); break;
    case CDE_W_PROGRESS: paint_progress(w); break;
    default: break;
    }
    widget_end(w);
    if (w->win >= 0) screen_dirty = 1;
}

/* ---- window chrome -------------------------------------------------- */

static void paint_caption_button(int x, int y, int kind, int hover) {
    uint8_t fill = hover ? (kind == 2 ? GFX_RED : GFX_LBLUE) : GFX_GREY;
    gfx_fill_rect(x, y, CAP_BTN, CAP_BTN, fill);
    gfx_rect(x, y, CAP_BTN, CAP_BTN, GFX_BLACK);
    uint8_t ink = hover && kind == 2 ? GFX_WHITE : GFX_BLACK;
    /* glyphs scaled for the 9x9 caption button (the 8x12 UI font) */
    if (kind == 0) {                 /* minimise: underscore */
        gfx_hline(x + 2, y + 6, 5, ink);
    } else if (kind == 1) {          /* maximise: square */
        gfx_rect(x + 2, y + 2, 5, 5, ink);
        gfx_hline(x + 2, y + 2, 5, ink);
    } else {                         /* close: X */
        gfx_line(x + 2, y + 2, x + 6, y + 6, ink);
        gfx_line(x + 6, y + 2, x + 2, y + 6, ink);
    }
}

/* ---- menu labels ----------------------------------------------------
 * Win32 convention: an '&' marks the accelerator character, which is drawn
 * underlined and not shown otherwise.  "&New" displays as "New" with the N
 * underlined, and pressing N while the menu is open activates the item. */
static char menu_accel(const char *s) {
    for (; s && *s; s++)
        if (*s == '&' && s[1])
            return (s[1] >= 'A' && s[1] <= 'Z') ? (char)(s[1] + 32) : s[1];
    return 0;
}

static int menu_label_w(const char *s) {
    int n = 0;
    for (; s && *s; s++) {
        if (*s == '&' && s[1]) s++;
        n++;
    }
    return n * GFX_GLYPH_W;
}

static void menu_label(int x, int y, int maxw, uint8_t color, const char *s) {
    if (!s) return;
    int fit = maxw / GFX_GLYPH_W;
    if (fit <= 0) return;
    int vis = 0;
    for (const char *q = s; *q; q++) if (*q != '&') vis++;
    int trunc = vis > fit;
    int show = trunc ? (fit >= 4 ? fit - 3 : fit) : vis;
    int cx = x, accel = 0, drawn = 0;
    for (; *s && drawn < show; s++) {
        if (*s == '&' && s[1]) { accel = 1; continue; }
        char b[2] = { *s, 0 };
        gfx_text(cx, y, color, b);
        if (accel) { gfx_hline(cx, y + GFX_GLYPH_H, GFX_GLYPH_W, color); accel = 0; }
        cx += GFX_GLYPH_W;
        drawn++;
    }
    if (trunc) {
        int dots = fit - show;
        for (int d = 0; d < dots; d++, cx += GFX_GLYPH_W) {
            char b[2] = { '.', 0 };
            gfx_text(cx, y, color, b);
        }
    }
}

/* First selectable item of the open drop-down.  Windows highlights an item
 * as soon as a menu opens so the arrow keys / Enter have something to act
 * on, and so a keyboard-only user can see where they are. */
static int menu_first_item(const cde_win_t *w) {
    if (w->open_menu < 0) return -1;
    int n = w->mi_n[w->open_menu];
    for (int i = 0; i < n; i++)
        if (!(w->mi[w->open_menu][i].flags &
              (CDE_MENU_SEP | CDE_MENU_DISABLED)))
            return i;
    return -1;
}

static void paint_menubar(cde_win_t *w, int fw) {
    int y = w->y + 1 + TITLE_H;
    gfx_fill_rect(w->x + 1, y, fw - 2, MENU_H, GFX_GREY);
    gfx_hline(w->x + 1, y + MENU_H - 1, fw - 2, GFX_DARKGREY);
    int tx = w->x + 3;
    for (int i = 0; i < w->menu_n; i++) {
        int tw = menu_label_w(w->menu_t[i]) + 10;
        w->menu_x[i] = tx;
        if (i == w->open_menu) {
            gfx_fill_rect(tx, y + 1, tw, MENU_H - 1, GFX_BLUE);
            menu_label(tx + 5, y + 2, tw - 8, GFX_WHITE, w->menu_t[i]);
        } else {
            menu_label(tx + 5, y + 2, tw - 8, GFX_BLACK, w->menu_t[i]);
        }
        tx += tw;
    }
}

/* Geometry of the open drop-down.  Painting, hit-testing and hover all go
 * through this one function: duplicating the layout used to make the popup
 * clickable only at the position it would have had without the on-screen
 * clamp, so menus near the bottom/right edge reacted in the wrong place. */
static int menubar_title_x(const cde_win_t *w, int idx) {
    int tx = w->x + 3;
    for (int i = 0; i < idx && i < w->menu_n; i++)
        tx += menu_label_w(w->menu_t[i]) + 10;
    return tx;
}

static void dropdown_rect(const cde_win_t *w, int *rx, int *ry,
                          int *rw, int *rh) {
    int n = (w->open_menu >= 0) ? w->mi_n[w->open_menu] : 0;
    int mw = 60;
    for (int i = 0; i < n; i++) {
        int l = menu_label_w(w->mi[w->open_menu][i].label) + 26;
        if (l > mw) mw = l;
    }
    if (mw > 160) mw = 160;
    int mh = 4;
    for (int i = 0; i < n; i++)
        mh += (w->mi[w->open_menu][i].flags & CDE_MENU_SEP) ? MENU_SEP_H
                                                            : MENU_ITEM_H;
    int mx = menubar_title_x(w, w->open_menu >= 0 ? w->open_menu : 0);
    int my = w->y + 1 + TITLE_H + MENU_H;
    if (mx + mw > GFX_W) mx = GFX_W - mw;
    if (mx < 0) mx = 0;
    if (my + mh > WORK_H) my = WORK_H - mh;
    if (my < 0) my = 0;
    *rx = mx; *ry = my; *rw = mw; *rh = mh;
}

static void paint_dropdown(cde_win_t *w) {
    if (w->open_menu < 0 || w->open_menu >= w->menu_n) return;
    int n = w->mi_n[w->open_menu];
    if (n <= 0) return;

    int mx, my, mw, mh;
    dropdown_rect(w, &mx, &my, &mw, &mh);

    gfx_fill_rect(mx + 2, my + 2, mw, mh, GFX_DARKGREY);   /* shadow */
    gfx_fill_rect(mx, my, mw, mh, GFX_WHITE);
    gfx_rect(mx, my, mw, mh, GFX_BLACK);

    int y = my + 2;
    for (int i = 0; i < n; i++) {
        int flags = w->mi[w->open_menu][i].flags;
        if (flags & CDE_MENU_SEP) {
            gfx_hline(mx + 3, y + 2, mw - 6, GFX_DARKGREY);
            y += MENU_SEP_H;
            continue;
        }
        int hover = (i == w->hover_item) && !(flags & CDE_MENU_DISABLED);
        if (hover) gfx_fill_rect(mx + 1, y, mw - 2, MENU_ITEM_H - 1, GFX_BLUE);
        uint8_t tc = (flags & CDE_MENU_DISABLED) ? GFX_DARKGREY
                    : (hover ? GFX_WHITE : GFX_BLACK);
        if (flags & CDE_MENU_CHECKED) {
            gfx_line(mx + 4, y + 4, mx + 6, y + 6, tc);
            gfx_line(mx + 6, y + 6, mx + 9, y + 2, tc);
        }
        menu_label(mx + 13, y + 2, mw - 16, tc,
                   w->mi[w->open_menu][i].label);
        y += MENU_ITEM_H;
    }
}

static int name_eq(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *b && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

int cde_theme_count(void) { return CDE_THEME_N; }

const char *cde_theme_at(int i) {
    return (i >= 0 && i < CDE_THEME_N) ? cde_themes[i].name : 0;
}

const char *cde_theme_name(void) { return cde_themes[cde_theme].name; }

int cde_set_theme(const char *name) {
    if (!name || !*name) return -1;
    for (int i = 0; i < CDE_THEME_N; i++) {
        if (name_eq(name, cde_themes[i].name)) {
            cde_theme = i;
            if (cde_is_active()) cde_redraw();
            return 0;
        }
    }
    return -1;
}

static void paint_win_frame(cde_win_t *w) {
    if (!w->used || w->minimized) return;
    int gl = guest_layer_begin(w->guest);   /* guest windows are chrome */

    /* A window a hosted GUI program created (w->guest) already lives inside
     * the host window the desktop made for it.  Painting a second full frame
     * + caption on top gave the "double window" look.  Draw only its client
     * buffer (including the old caption strip so nothing is cut off) and let
     * the host frame be the single visible chrome. */
    if (w->guest) {
        int cx = win_cx(w), cy = win_cy(w);
        int top = w->y + 1;                 /* where the guest caption began */
        int ph = cy + w->ch - top;          /* cover caption + client */
        gfx_fill_rect(w->x + 1, top, w->cw, ph, GFX_WHITE);
        gfx_blit(w->buf, w->cw * gfx_scale(), cx, cy, w->cw, w->ch);
        if (w->status[0]) {
            int sy = cy + w->ch;
            gfx_fill_rect(cx, sy, w->cw, STATUS_H, GFX_GREY);
            gfx_hline(cx, sy, w->cw, GFX_DARKGREY);
            text_clip(cx + 4, sy + 2, w->cw - 8, GFX_BLACK, w->status);
        }
        guest_layer_end(gl);
        return;
    }

    int fw = win_fw(w), fh = win_fh(w);
    int active = w->focused;

    const cde_theme_t *th = &cde_themes[cde_theme];
    int r = th->corner;
    if (r > fw / 2) r = fw / 2;
    if (r > fh / 2) r = fh / 2;

    if (th->shadow) {
        if (r) {
            gfx_shadow(w->x + fw,     w->y + 2,  2, fh);
            gfx_shadow(w->x + 2,      w->y + fh, fw, 2);
        } else {
            gfx_fill_rect(w->x + 2, w->y + 2, fw, fh, GFX_DARKGREY);
        }
    }

    /* frame + caption */
    if (gfx_bpp() == 32 && !w->guest) {
        /* Aero glass: translucent frame, then a caption bar whose backdrop
         * (wallpaper / lower window already on the back buffer) is blurred
         * by px_glass_rect() and blended with an Aero blue tint + sheen. */
        if (r) px_round_rect(w->x, w->y, fw, fh, r, ARGB(150, 18, 36, 68));
        else   px_fill(w->x, w->y, fw, fh, ARGB(150, 18, 36, 68));
        uint32_t tint = active ? 0x4A86CEu : 0x606C80u;
        px_glass_rect(w->x + 1, w->y + 1, w->cw, TITLE_H, tint,
                      active ? 140 : 104);
        /* bright top rim + caption divider + subtle side/bottom edge */
        px_fill(w->x + 3, w->y + 1, fw - 6, 1, ARGB(135, 255, 255, 255));
        px_fill(w->x + 1, w->y + 1 + TITLE_H, w->cw, 1, ARGB(110, 8, 20, 40));
        px_fill(w->x, w->y + (r ? 2 : 1), 1, fh - (r ? 4 : 2), ARGB(95, 0, 0, 0));
        px_fill(w->x + fw - 1, w->y + (r ? 2 : 1), 1, fh - (r ? 4 : 2), ARGB(95, 0, 0, 0));
        px_fill(w->x + (r ? 2 : 1), w->y + fh - 1, fw - (r ? 4 : 2), 1, ARGB(110, 0, 0, 0));
    } else if (r) {
        gfx_fill_round_rect(w->x, w->y, fw, fh, r, GFX_BLACK);
        gfx_fill_round_rect(w->x + 1, w->y + 1, fw - 2, fh - 2,
                            r > 1 ? r - 1 : 1, GFX_GREY);
        /* captions on a rounded frame get the radius on their top corners */
        if (th->gradient && active)
            gfx_vgradient_round(w->x + 1, w->y + 1, w->cw, TITLE_H + r,
                                r > 1 ? r - 1 : 1, th->title_top, th->title_bot);
        else
            gfx_fill_round_rect(w->x + 1, w->y + 1, w->cw, TITLE_H + r,
                                r > 1 ? r - 1 : 1,
                                active ? th->title_top : th->title_idle);
    } else {
        gfx_fill_rect(w->x, w->y, fw, fh, GFX_GREY);
        gfx_fill_rect(w->x + 1, w->y + 1, w->cw, TITLE_H,
                      active ? th->title_top : th->title_idle);
        gfx_rect(w->x, w->y, fw, fh, GFX_BLACK);
    }

    /* caption buttons, right to left: close, maximise, minimise */
    int bx = w->x + fw - 2 - CAP_BTN;
    paint_caption_button(bx, w->y + 2, 2, w->hover_close);
    bx -= CAP_BTN + 1;
    paint_caption_button(bx, w->y + 2, 1, w->hover_max);
    bx -= CAP_BTN + 1;
    paint_caption_button(bx, w->y + 2, 0, w->hover_min);

    /* title text, clipped so it never runs under the buttons */
    int tw = bx - (w->x + 4) - 2;
    text_clip(w->x + 4, w->y + 1 + (TITLE_H - GFX_GLYPH_H) / 2, tw,
              (active || gfx_bpp() == 32) ? GFX_WHITE : GFX_BLACK,
              w->title[0] ? w->title : "window");

    if (w->menu_n) paint_menubar(w, fw);

    /* client area: white backing + the app's buffer */
    int cx = win_cx(w), cy = win_cy(w);
    gfx_fill_rect(cx, cy, w->cw, w->ch, GFX_WHITE);
    gfx_blit(w->buf, w->cw * gfx_scale(), cx, cy, w->cw, w->ch);

    /* status bar */
    if (w->status[0]) {
        int sy = cy + w->ch;
        gfx_fill_rect(cx, sy, w->cw, STATUS_H, GFX_GREY);
        gfx_hline(cx, sy, w->cw, GFX_DARKGREY);
        text_clip(cx + 4, sy + 2, w->cw - 8, GFX_BLACK, w->status);
    }

    /* resize grip */
    int gx = w->x + fw - 9, gy = w->y + fh - 9;
    for (int i = 0; i < 3; i++)
        gfx_line(gx + 5 - i * 2, gy + 5, gx + 5, gy + 5 - i * 2,
                 w->hover_grip ? GFX_WHITE : GFX_DARKGREY);
    guest_layer_end(gl);
}

/* ---- desktop shell: wallpaper, icons, Start menu (API 2.8) ---------- */

#define CDE_MAX_ICONS 16
#define CDE_START_MAX 12
#define ICON_CELL_H   50

typedef struct {
    int  used;
    int  x, y;
    int  kind;
    int  tag;
    int  id;
    int  sel;
    char label[64];
} cde_icon_t;

static cde_icon_t icons[CDE_MAX_ICONS];
static int        icon_n;
static uint8_t    desk_bg = GFX_DARKGREY;

typedef struct {
    char label[28];
    int  tag;
    int  flags;
    int  icon;              /* CDE_START_ICON_* */
} start_item_t;

/* Fixed taskbar launchers (API 2.29): pinned shortcuts read by the desktop
 * from /etc/taskbar/*.cl.  Drawn as compact icon buttons right of Start;
 * clicking one emits CDE_EVT_MENU with the item's tag, so it launches exactly
 * like a Start-menu entry.  x/w are the hit rect filled by paint_taskbar(). */
#define CDE_TASKBAR_LAUNCH_MAX 6
typedef struct {
    char label[20];
    int  tag;
    int  icon;
    int  x, w;
} taskbar_launcher_t;
static struct {
    int n;
    taskbar_launcher_t it[CDE_TASKBAR_LAUNCH_MAX];
} tblaunch = {0};

/* Win7-style two-column Start menu (API 2.28).  The left white column
 * holds pinned programs + All programs + search; the right glass column
 * holds the user/avatar, system places and the Shut down button. */
static struct {
    int  enabled;
    int  open;
    int  hover;             /* highlighted VIRTUAL item, -1 = none */
    int  n;
    char label[16];
    start_item_t it[CDE_START_MAX];
    int  rn;
    start_item_t side[CDE_START_SIDE_MAX];
    char user[24];
    char programs[24];
    int  programs_tag;
    int  programs_used;
    char shutdown[24];
    int  shutdown_tag;
    int  shutdown_used;
    char search[36];
} startm = { .hover = -1, .label = "Start",
             .programs = "All programs", .shutdown = "Shut down",
             .search = "Search programs and files" };

static int start_w = 32;

/* defined further down; the popup / guest code below needs them */
static void compose(void);
static void cursor_show(void);
static int  focused_win(void);

/* ---- context (popup) menus -----------------------------------------
 *
 * Unlike a menu-bar drop-down, a context menu is not owned by a window: it
 * has to survive being drawn outside the client area that opened it, above
 * other windows and above the taskbar.  So it lives in its own little state
 * machine and is painted last by compose() -- the same trick the Start menu
 * uses.  The app fills it with cde_popup_item() and the core does all the
 * hit-testing, hover tracking, keyboard selection and dismissal.
 */
static struct {
    int  open;
    int  x, y;
    int  n;
    int  hover;
    int  owner;                  /* window that opened it (informational) */
    struct {
        char label[28];
        int  tag;
        int  flags;
    } it[CDE_POPUP_MAX];
} popm = { .hover = -1, .owner = -1 };

static void popup_rect(int *rx, int *ry, int *rw, int *rh) {
    int mw = 72;
    for (int i = 0; i < popm.n; i++) {
        int l = menu_label_w(popm.it[i].label) + 28;
        if (l > mw) mw = l;
    }
    if (mw > GFX_W - 8) mw = GFX_W - 8;
    int mh = 4;
    for (int i = 0; i < popm.n; i++)
        mh += (popm.it[i].flags & CDE_MENU_SEP) ? MENU_SEP_H : MENU_ITEM_H;
    int x = popm.x, y = popm.y;
    /* keep the whole popup on screen: flip left/up when it would overflow */
    if (x + mw > GFX_W - 2) x = GFX_W - 2 - mw;
    if (y + mh > WORK_H - 1) y = WORK_H - 1 - mh;
    if (x < 1) x = 1;
    if (y < 1) y = 1;
    *rx = x; *ry = y; *rw = mw; *rh = mh;
}

static void paint_popup(void) {
    if (!popm.open || popm.n <= 0) return;
    int x, y, w, h;
    popup_rect(&x, &y, &w, &h);
    box_rect(x, y, w, h, GFX_GREY, 1);
    int iy = y + 2;
    for (int i = 0; i < popm.n; i++) {
        int fl = popm.it[i].flags;
        if (fl & CDE_MENU_SEP) {
            gfx_hline(x + 4, iy + 2, w - 8, GFX_DARKGREY);
            gfx_hline(x + 4, iy + 3, w - 8, GFX_WHITE);
            iy += MENU_SEP_H;
            continue;
        }
        int hot = (i == popm.hover) && !(fl & CDE_MENU_DISABLED);
        if (hot) gfx_fill_rect(x + 2, iy, w - 4, MENU_ITEM_H - 1, GFX_BLUE);
        uint8_t col = (fl & CDE_MENU_DISABLED) ? GFX_DARKGREY
                                              : (hot ? GFX_WHITE : GFX_BLACK);
        menu_label(x + 12, iy + 2, w - 16, col, popm.it[i].label);
        iy += MENU_ITEM_H;
    }
}

static int popup_item_at(int mx, int my) {
    if (!popm.open || popm.n <= 0) return -1;
    int x, y, w, h;
    popup_rect(&x, &y, &w, &h);
    if (mx < x || mx >= x + w || my < y || my >= y + h) return -1;
    int iy = y + 2;
    for (int i = 0; i < popm.n; i++) {
        int fl = popm.it[i].flags;
        int ih = (fl & CDE_MENU_SEP) ? MENU_SEP_H : MENU_ITEM_H;
        if (!(fl & CDE_MENU_SEP) && my >= iy && my < iy + ih)
            return (fl & CDE_MENU_DISABLED) ? -2 : i;
        iy += ih;
    }
    return -1;
}

/* close the popup and tell the app whether an item was chosen */
static void popup_dismiss(int chosen) {
    if (!popm.open) return;
    popm.open = 0;
    popm.hover = -1;
    popm.n = 0;
    screen_dirty = 1;
    push_simple(CDE_EVT_POPUP_CLOSE, -1, 0, 0, 0, 0, chosen);
}

int cde_popup_start(int x, int y) {
    if (!cde_active) return 0;
    /* opening a popup closes every menu-bar drop-down first */
    for (int i = 0; i < CDE_MAX_WINS; i++) wins[i].open_menu = -1;
    startm.open = 0;
    popm.open = 1;
    popm.x = x;
    popm.y = y;
    popm.n = 0;
    popm.hover = -1;
    popm.owner = focused_win();
    return 1;
}

int cde_popup_item(const char *label, int tag, int flags) {
    if (!popm.open) return -1;
    if (popm.n >= CDE_POPUP_MAX) return -1;
    int i = popm.n++;
    c_cpy(popm.it[i].label, label ? label : "", sizeof(popm.it[i].label));
    popm.it[i].tag = tag;
    popm.it[i].flags = flags;
    return i;
}

void cde_popup_show(void) {
    if (!popm.open) return;
    if (popm.n < 1) { popup_dismiss(0); return; }
    /* preselect the first enabled item so a keyboard user has a target */
    popm.hover = -1;
    for (int i = 0; i < popm.n; i++)
        if (!(popm.it[i].flags & (CDE_MENU_SEP | CDE_MENU_DISABLED))) {
            popm.hover = i;
            break;
        }
    screen_dirty = 1;
    compose();
    cursor_show();
    gfx_flush();
}

void cde_popup_close(void) { popup_dismiss(0); }
int  cde_popup_is_open(void) { return popm.open; }

/* ---- guest programs hosted in a window ------------------------------
 *
 * A GUI CE program calls cde_enter() and expects the whole screen.  When
 * the desktop wants to run one inside a window it calls cde_guest_begin()
 * first: from then on the guest's drawing lands on a private 320x200
 * surface (the base gfx target), cde_enter() no longer resets the desktop,
 * the guest's windows are tagged so they can be reaped afterwards and the
 * host window shows a viewport of that surface.
 */
static int      guest_win_depth;

static void guest_tgt_screen(void) {
    if (guest_mode) gfx_set_base(0, 0, 0);
    else gfx_end_target();
}

static void guest_tgt_base(void) {
    if (guest_mode && guest_fb) gfx_set_base(guest_fb, GFX_W, GFX_H);
    else gfx_end_target();
}

static void guest_reap(void) {
    for (int i = 0; i < CDE_MAX_WINS; i++)
        if (wins[i].used && wins[i].guest) {
            if (wins[i].buf) kfree(wins[i].buf);
            wins[i].used = 0;
            wins[i].buf = 0;
        }
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].guest) {
            /* struct assignment would pull in memcpy; this file is freestanding */
            for (int k = i; k < widget_n - 1; k++)
                for (uint32_t b = 0; b < sizeof(cde_widget_t); b++)
                    ((uint8_t *)&widgets[k])[b] = ((uint8_t *)&widgets[k + 1])[b];
            widget_n--;
            i--;
        }
}

int cde_guest_begin(int cw, int ch, const char *title) {
    if (!cde_active) return -2;
    if (guest_mode) return -3;
    /* Use the full available work area.  The old code forced an 8:5
     * letterbox (318x167 -> a 267x167 view), squeezing the 320x200 guest
     * surface to 0.83x; a 1px font stroke was sampled away on every other
     * row and text turned into unreadable bars.  Filling the client keeps
     * the horizontal scale at ~1:1 (text stays crisp) with only a mild
     * vertical compression, which is far less damaging to glyphs. */
    int max_ch = WORK_H - TITLE_H - 2;
    if (ch > max_ch) ch = max_ch;
    if (cw > GFX_W - 2) cw = GFX_W - 2;
    int id = cde_win_create(1, 0, cw, ch, title, -2);
    if (id < 0) return -4;
    /* Device pixels, not logical ones: gfx_set_target() scales every
     * coordinate by gfx_scale(), so a 320x200 surface needs 640x400 bytes
     * in 2x mode.  Allocating only 320x200 and then drawing at 2x wrote
     * ~192 KiB past the block and silently corrupted the kernel heap --
     * the symptom was a random "cannot create a window" a bit later. */
    int sc0 = gfx_scale();
    uint32_t fbsz = (uint32_t)GFX_W * sc0 * (uint32_t)GFX_H * sc0;
    guest_fb = (uint8_t *)kmalloc(fbsz);
    if (!guest_fb) { cde_win_close(id); return -5; }
    for (uint32_t i = 0; i < fbsz; i++) guest_fb[i] = GFX_GREY;
    guest_ovl = (uint8_t *)kmalloc(fbsz);
    if (guest_ovl)
        for (uint32_t i = 0; i < fbsz; i++) guest_ovl[i] = GUEST_KEY;
    guest_saved_focus = focus_widget;
    guest_mode = 1;
    guest_host = id;
    guest_host_pid = proc_current_pid();
    guest_quit = 0;
    guest_win_depth = 0;
    guest_layer_depth = 0;
    gfx_set_base(guest_fb, GFX_W, GFX_H);
    screen_dirty = 1;
    return id;
}

void cde_guest_end(void) {
    if (!guest_mode) return;
    guest_mode = 0;
    guest_quit = 0;
    guest_layer_depth = 0;
    gfx_set_base(0, 0, 0);
    guest_reap();
    if (guest_host >= 0 && wins[guest_host].used) cde_win_close(guest_host);
    guest_host = -1;
    guest_host_pid = 0;
    if (guest_fb) { kfree(guest_fb); guest_fb = 0; }
    if (guest_ovl) { kfree(guest_ovl); guest_ovl = 0; }
    /* the guest cleared the focus when it started; give it back so the
     * terminal still takes keys after the program window is closed */
    focus_widget = 0;
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == guest_saved_focus && widgets[i].kind)
            focus_widget = guest_saved_focus;
    guest_saved_focus = 0;
    screen_dirty = 1;
    compose();
    cursor_show();
    gfx_flush();
}

int  cde_guest_active(void) { return guest_mode; }

/* 1 while the highlighted window belongs to a hosted program.  The desktop
 * shell uses this to stay off the shared CDE widgets while the guest runs:
 * both processes call into the same kernel CDE state, so only the side that
 * owns the keyboard/mouse may mutate it in a given frame. */
int cde_guest_owns_input(void) {
    if (!guest_mode || guest_host < 0 || !wins[guest_host].used ||
        !wins[guest_host].focused) {
        for (int i = 0; i < CDE_MAX_WINS; i++)
            if (wins[i].used && wins[i].guest && wins[i].focused) return 1;
        return 0;
    }
    return 1;
}

void cde_win_title(int id, const char *title) {
    if (id < 0 || id >= CDE_MAX_WINS || !wins[id].used) return;
    c_cpy(wins[id].title, title ? title : "", sizeof(wins[id].title));
    screen_dirty = 1;
}

/* The surface is scaled to the window now, so every pixel of the program is
 * on screen at once and there is nothing left to scroll.  The call stays in
 * the ABI (a program may have learned to use it) and simply does nothing. */
void cde_guest_pan(int dx, int dy) {
    (void)dx; (void)dy;
}

/* Blit the guest surface into the host window's client buffer at native 2x
 * device pixels -- no downscale, so 8x12 glyphs keep every stroke.  Runs
 * before the frames are painted so a normal window ends up holding the
 * picture. */
static void guest_paint(void) {
    if (!guest_mode || guest_host < 0 || !guest_fb) return;
    cde_win_t *w = &wins[guest_host];
    if (!w->used || !w->buf) return;
    int cw = w->cw, ch = w->ch, sc = gfx_scale();
    if (cw <= 0 || ch <= 0) return;
    int dpitch = cw * sc;
    int spitch = GFX_W * sc;                 /* the surface is in device px */

    /* 1:1 physical-pixel blit -- the guest surface is drawn at the display's
     * native 2x resolution (640x400 device px, 8x12 physical font glyphs).
     * Any downscale threw away thin strokes: a single nearest/centre tap cut
     * ~23% of a glyph's ink and the "farthest from GFX_GREY" trick ate all
     * black-on-white text entirely.  Copying device pixels verbatim keeps
     * every glyph pixel, i.e. the window shows the guest at full 2x detail.
     * The work-area client (~318x172 logical = 636x344 device) is a little
     * shorter than the 400-row surface, so the bottom status rows fall
     * outside the window; GUI programs draw their content in the top rows. */
    int copy_w = cw * sc, copy_h = ch * sc;
    if (copy_w > GFX_W * sc) copy_w = GFX_W * sc;
    if (copy_h > GFX_H * sc) copy_h = GFX_H * sc;
    for (int y = 0; y < copy_h; y++) {
        uint8_t *drow = w->buf + (uint32_t)y * (uint32_t)dpitch;
        const uint8_t *srow = guest_fb + (uint32_t)y * (uint32_t)spitch;
        for (int x = 0; x < copy_w; x++) {
            uint8_t px = srow[x];
            if (guest_ovl) {
                uint8_t ov = guest_ovl[(uint32_t)y * (uint32_t)spitch + (uint32_t)x];
                if (ov != GUEST_KEY) px = ov;
            }
            drow[x] = px;
        }
    }
    /* any client rows/columns beyond the surface stay black */
    for (int y = copy_h; y < ch * sc; y++) {
        uint8_t *drow = w->buf + (uint32_t)y * (uint32_t)dpitch;
        for (int x = 0; x < cw * sc; x++) drow[x] = GFX_BLACK;
    }
}

static void paint_icon_glyph(int x, int y, int kind) {
    switch (kind) {
    case CDE_ICON_COMPUTER:
        gfx_fill_rect(x + 1, y + 2, 22, 16, GFX_GREY);
        gfx_rect(x + 1, y + 2, 22, 16, GFX_BLACK);
        gfx_fill_rect(x + 3, y + 4, 18, 11, GFX_LGREEN);
        gfx_fill_rect(x + 8, y + 18, 8, 3, GFX_DARKGREY);
        gfx_fill_rect(x + 4, y + 21, 16, 3, GFX_GREY);
        gfx_rect(x + 4, y + 21, 16, 3, GFX_BLACK);
        break;
    case CDE_ICON_FOLDER:
        gfx_fill_rect(x + 2, y + 3, 9, 4, GFX_YELLOW);
        gfx_rect(x + 2, y + 3, 9, 4, GFX_BLACK);
        gfx_fill_rect(x + 2, y + 6, 20, 14, GFX_YELLOW);
        gfx_rect(x + 2, y + 6, 20, 14, GFX_BLACK);
        gfx_hline(x + 3, y + 8, 18, GFX_WHITE);
        break;
    case CDE_ICON_TERMINAL:
        gfx_fill_rect(x + 1, y + 2, 22, 18, GFX_BLACK);
        gfx_rect(x + 1, y + 2, 22, 18, GFX_WHITE);
        gfx_text(x + 3, y + 2, GFX_LGREEN, ">");
        gfx_text(x + 11, y + 2, GFX_LGREEN, "_");
        gfx_fill_rect(x + 6, y + 21, 12, 2, GFX_GREY);
        break;
    case CDE_ICON_EDITOR:
        gfx_fill_rect(x + 4, y + 1, 17, 22, GFX_WHITE);
        gfx_rect(x + 4, y + 1, 17, 22, GFX_BLACK);
        for (int i = 0; i < 4; i++)
            gfx_hline(x + 7, y + 6 + i * 4, 11 - (i & 1) * 3, GFX_DARKGREY);
        break;
    default:                                  /* CDE_ICON_APP */
        gfx_fill_rect(x + 1, y + 3, 22, 18, GFX_GREEN);
        gfx_rect(x + 1, y + 3, 22, 18, GFX_BLACK);
        gfx_fill_rect(x + 5, y + 7, 4, 4, GFX_WHITE);
        gfx_fill_rect(x + 15, y + 7, 4, 4, GFX_WHITE);
        gfx_fill_rect(x + 5, y + 15, 14, 3, GFX_BLACK);
        break;
    }
}

static void icon_text_n(int x, int y, uint8_t color, const char *s, int n) {
    for (int i = 0; i < n && s[i]; i++) {
        char b[2] = { s[i], 0 };
        gfx_text(x + i * GFX_GLYPH_W, y, color, b);
    }
}

/* centered one-line label around the icon centre */
static void icon_line_center(int cx, int y, uint8_t color, const char *s, int n) {
    if (n <= 0) return;
    int tw = n * GFX_GLYPH_W;
    int lx = cx - tw / 2;
    if (lx < 2) lx = 2;
    if (lx + tw > GFX_W - 2) lx = GFX_W - 2 - tw;
    icon_text_n(lx, y, color, s, n);
}

/* full-name tooltip drawn below/above the selected icon */
static void icon_tooltip(cde_icon_t *ic) {
    const char *s = ic->label;
    int n = c_len(s);
    if (n <= 0) return;
    int maxc = 52;
    int lines = (n + maxc - 1) / maxc;
    if (lines < 1) lines = 1;
    if (lines > 4) lines = 4;
    int lw = (n < maxc ? n : maxc) * GFX_GLYPH_W;
    int bw = lw + 8;
    int bh = lines * 9 + 6;
    int bx = ic->x + 12 - bw / 2;
    if (bx < 2) bx = 2;
    if (bx + bw > GFX_W - 2) bx = GFX_W - 2 - bw;
    int by = ic->y + 24 + 2;
    if (by + bh > WORK_H - 2) by = ic->y - bh - 2;
    if (by < 1) by = 1;
    gfx_fill_rect(bx, by, bw, bh, GFX_BLUE);
    gfx_rect(bx, by, bw, bh, GFX_WHITE);
    int y = by + 3;
    for (int ln = 0; ln < lines; ln++) {
        int start = ln * maxc;
        int cnt = n - start;
        if (cnt > maxc) cnt = maxc;
        if (cnt > 0) icon_text_n(bx + 4, y, GFX_WHITE, s + start, cnt);
        y += 9;
    }
}

static void paint_icon(cde_icon_t *ic) {
    paint_icon_glyph(ic->x, ic->y, ic->kind);
    int cx = ic->x + 12;
    int n = c_len(ic->label);

    if (ic->sel) {
        /* selected: outline the icon and show the full name in a tooltip */
        gfx_rect(ic->x - 2, ic->y - 2, 28, 28, GFX_WHITE);
        icon_tooltip(ic);
        return;
    }

    const int MAXC = 22;
    if (n <= MAXC) {
        icon_line_center(cx, ic->y + 25, GFX_WHITE, ic->label, n);
    } else {
        icon_line_center(cx, ic->y + 25, GFX_WHITE, ic->label, MAXC);
        int remain = n - MAXC;
        if (remain <= MAXC) {
            icon_line_center(cx, ic->y + 34, GFX_WHITE, ic->label + MAXC, remain);
        } else {
            /* second line: show MAXC-3 chars + "..." */
            char b[32];
            int k = MAXC - 3;
            int total = 0;
            for (int i = 0; i < k && ic->label[MAXC + i]; i++) b[total++] = ic->label[MAXC + i];
            b[total++] = '.'; b[total++] = '.'; b[total++] = '.';
            icon_line_center(cx, ic->y + 34, GFX_WHITE, b, total);
        }
    }
}

static void paint_icons(void) {
    /* selection tooltips must be drawn last so they stay on top */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < CDE_MAX_ICONS; i++)
            if (icons[i].used && icons[i].sel == pass)
                paint_icon(&icons[i]);
}

static int icon_at(int mx, int my) {
    for (int i = CDE_MAX_ICONS - 1; i >= 0; i--) {
        cde_icon_t *ic = &icons[i];
        if (!ic->used) continue;
        if (mx >= ic->x - 34 && mx < ic->x + 60 &&
            my >= ic->y - 2 && my < ic->y + 50)
            return i;
    }
    return -1;
}

/* ---- Win7-style two-column Start menu --------------------------------- */
#define ST_MENU_W     236
#define ST_MENU_H     168
#define ST_LEFT_FRAC  140          /* left column width at 236 total */

typedef struct {
    int x, y, w, h, lw, rw;
    int top, ih, list_bottom;
    int prog_y, prog_h, search_y, search_h;
    int side_y0, side_h, side_shown;
    int shut_y, shut_h;
} start_geo_t;

static void start_geo(start_geo_t *g) {
    int w = ST_MENU_W, h = ST_MENU_H;
    if (w > GFX_W - 4) w = GFX_W - 4;
    int maxh = GFX_H - TASKBAR_H - 4;
    if (h > maxh) h = maxh;
    g->w = w; g->h = h;
    g->x = 2;
    g->y = GFX_H - TASKBAR_H - 2 - h;
    if (g->y < 2) g->y = 2;
    g->lw = (w * ST_LEFT_FRAC) / ST_MENU_W;
    if (g->lw < 96) g->lw = w - 76;
    g->rw = w - g->lw;
    g->search_h = 15;
    g->search_y = g->y + h - 3 - g->search_h;
    g->prog_h = 14;
    g->prog_y = g->search_y - 4 - g->prog_h;
    g->top = g->y + 5;
    int bottom = startm.programs_used ? g->prog_y - 4 : g->search_y - 4;
    g->list_bottom = bottom;
    if (startm.n > 0) {
        int avail = bottom - g->top;
        g->ih = avail / startm.n;
        if (g->ih > 18) g->ih = 18;
        if (g->ih < 13) g->ih = 13;
    } else {
        g->ih = 18;
    }
    g->shut_h = 15;
    g->shut_y = g->y + h - 3 - g->shut_h;
    g->side_h = 14;
    g->side_y0 = g->y + 38;
    int fit = (g->shut_y - 4 - g->side_y0) / g->side_h;
    if (fit < 0) fit = 0;
    g->side_shown = startm.rn < fit ? startm.rn : fit;
}

static int start_total(void) {
    return startm.n + (startm.programs_used ? 1 : 0) + startm.rn +
           (startm.shutdown_used ? 1 : 0);
}
static int start_side_base(void) {
    return startm.n + (startm.programs_used ? 1 : 0);
}
static int start_shutdown_idx(void) {
    return start_side_base() + startm.rn;
}
static int start_vir_enabled(int idx) {
    if (idx < 0 || idx >= start_total()) return 0;
    int n = startm.n;
    if (idx < n)
        return !(startm.it[idx].flags & (CDE_MENU_SEP | CDE_MENU_DISABLED));
    idx -= n;
    if (startm.programs_used) {
        if (idx == 0) return 1;
        idx--;
    }
    if (idx < startm.rn)
        return !(startm.side[idx].flags & (CDE_MENU_SEP | CDE_MENU_DISABLED));
    idx -= startm.rn;
    return startm.shutdown_used && idx == 0;
}

/* 16x16 logical pixel-art icons for the white column */
static void paint_start_icon(int x, int y, int kind, int hot) {
    (void)hot;
    switch (kind) {
    case CDE_START_ICON_COMPUTER:
        gfx_fill_rect(x + 1, y + 2, 14, 9, GFX_GREY);
        gfx_rect(x + 1, y + 2, 14, 9, GFX_BLACK);
        gfx_fill_rect(x + 3, y + 4, 10, 5, GFX_LBLUE);
        gfx_fill_rect(x + 3, y + 4, 10, 2, GFX_LCYAN);
        gfx_fill_rect(x + 7, y + 11, 2, 2, GFX_DARKGREY);
        gfx_fill_rect(x + 4, y + 13, 8, 2, GFX_GREY);
        gfx_rect(x + 4, y + 13, 8, 2, GFX_BLACK);
        break;
    case CDE_START_ICON_TERMINAL:
        gfx_fill_rect(x + 1, y + 2, 14, 12, GFX_BLACK);
        gfx_rect(x + 1, y + 2, 14, 12, GFX_DARKGREY);
        gfx_text(x + 3, y + 4, GFX_LGREEN, ">");
        gfx_hline(x + 8, y + 10, 4, GFX_LGREEN);
        break;
    case CDE_START_ICON_EDITOR:
        gfx_fill_rect(x + 3, y + 1, 10, 14, GFX_WHITE);
        gfx_rect(x + 3, y + 1, 10, 14, GFX_BLACK);
        gfx_hline(x + 5, y + 4, 6, GFX_LBLUE);
        gfx_hline(x + 5, y + 7, 6, GFX_DARKGREY);
        gfx_hline(x + 5, y + 10, 4, GFX_DARKGREY);
        gfx_line(x + 10, y + 9, x + 14, y + 5, GFX_YELLOW);
        break;
    case CDE_START_ICON_FOLDER:
        gfx_fill_rect(x + 1, y + 3, 6, 3, GFX_YELLOW);
        gfx_rect(x + 1, y + 3, 6, 3, GFX_BLACK);
        gfx_fill_rect(x + 1, y + 5, 14, 9, GFX_YELLOW);
        gfx_rect(x + 1, y + 5, 14, 9, GFX_BLACK);
        gfx_hline(x + 2, y + 7, 12, GFX_WHITE);
        break;
    case CDE_START_ICON_SETTINGS:
        gfx_fill_rect(x + 7, y, 2, 3, GFX_DARKGREY);
        gfx_fill_rect(x + 7, y + 13, 2, 3, GFX_DARKGREY);
        gfx_fill_rect(x, y + 7, 3, 2, GFX_DARKGREY);
        gfx_fill_rect(x + 13, y + 7, 3, 2, GFX_DARKGREY);
        gfx_fill_circle(x + 8, y + 8, 6, GFX_DARKGREY);
        gfx_fill_circle(x + 8, y + 8, 4, GFX_GREY);
        gfx_fill_circle(x + 8, y + 8, 2, GFX_WHITE);
        gfx_pixel(x + 8, y + 8, GFX_BLACK);
        break;
    case CDE_START_ICON_CALC:
        gfx_fill_rect(x + 3, y + 1, 10, 14, GFX_DARKGREY);
        gfx_rect(x + 3, y + 1, 10, 14, GFX_BLACK);
        gfx_fill_rect(x + 5, y + 3, 6, 3, GFX_LGREEN);
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++)
                gfx_fill_rect(x + 5 + c * 2, y + 8 + r * 2, 1, 1,
                              (r == 2 && c == 2) ? GFX_YELLOW : GFX_WHITE);
        break;
    case CDE_START_ICON_INFO:
        gfx_fill_circle(x + 8, y + 8, 7, GFX_LBLUE);
        gfx_circle(x + 8, y + 8, 7, GFX_BLACK);
        gfx_fill_rect(x + 7, y + 7, 2, 5, GFX_WHITE);
        gfx_fill_rect(x + 7, y + 4, 2, 2, GFX_WHITE);
        break;
    case CDE_START_ICON_DOCS:
        gfx_fill_rect(x + 3, y + 1, 10, 14, GFX_WHITE);
        gfx_rect(x + 3, y + 1, 10, 14, GFX_BLACK);
        gfx_fill_rect(x + 5, y + 3, 6, 2, GFX_LBLUE);
        gfx_hline(x + 5, y + 7, 6, GFX_DARKGREY);
        gfx_hline(x + 5, y + 9, 6, GFX_DARKGREY);
        gfx_hline(x + 5, y + 11, 4, GFX_DARKGREY);
        break;
    case CDE_START_ICON_PICTURES:
        gfx_fill_rect(x + 1, y + 2, 14, 12, GFX_LCYAN);
        gfx_rect(x + 1, y + 2, 14, 12, GFX_BLACK);
        gfx_fill_circle(x + 11, y + 5, 2, GFX_YELLOW);
        gfx_fill_rect(x + 2, y + 11, 6, 3, GFX_GREEN);
        gfx_fill_rect(x + 9, y + 9, 5, 5, GFX_LGREEN);
        break;
    case CDE_START_ICON_MUSIC:
        gfx_fill_circle(x + 4, y + 11, 3, GFX_BLUE);
        gfx_fill_circle(x + 11, y + 9, 3, GFX_BLUE);
        gfx_vline(x + 6, y + 4, 8, GFX_BLUE);
        gfx_vline(x + 13, y + 2, 8, GFX_BLUE);
        gfx_line(x + 6, y + 4, x + 13, y + 2, GFX_BLUE);
        break;
    case CDE_START_ICON_GAMES:
        gfx_fill_rect(x + 1, y + 4, 14, 8, GFX_GREY);
        gfx_rect(x + 1, y + 4, 14, 8, GFX_BLACK);
        gfx_hline(x + 4, y + 8, 3, GFX_BLACK);
        gfx_vline(x + 5, y + 7, 3, GFX_BLACK);
        gfx_fill_circle(x + 11, y + 7, 1, GFX_RED);
        gfx_fill_circle(x + 13, y + 10, 1, GFX_YELLOW);
        break;
    case CDE_START_ICON_HELP:
        gfx_fill_circle(x + 8, y + 8, 7, GFX_LBLUE);
        gfx_circle(x + 8, y + 8, 7, GFX_BLACK);
        gfx_text(x + 6, y + 4, GFX_WHITE, "?");
        break;
    case CDE_START_ICON_CONTROL:
        gfx_fill_rect(x + 1, y + 2, 14, 12, GFX_GREY);
        gfx_rect(x + 1, y + 2, 14, 12, GFX_BLACK);
        gfx_hline(x + 3, y + 5, 10, GFX_DARKGREY);
        gfx_hline(x + 3, y + 8, 10, GFX_DARKGREY);
        gfx_hline(x + 3, y + 11, 10, GFX_DARKGREY);
        gfx_fill_rect(x + 5, y + 4, 2, 3, GFX_BLUE);
        gfx_fill_rect(x + 10, y + 7, 2, 3, GFX_BLUE);
        gfx_fill_rect(x + 6, y + 10, 2, 3, GFX_BLUE);
        break;
    case CDE_START_ICON_DEVICES:
        gfx_fill_rect(x + 4, y + 1, 8, 5, GFX_WHITE);
        gfx_rect(x + 4, y + 1, 8, 5, GFX_BLACK);
        gfx_fill_rect(x + 1, y + 6, 14, 7, GFX_GREY);
        gfx_rect(x + 1, y + 6, 14, 7, GFX_BLACK);
        gfx_fill_circle(x + 12, y + 9, 1, GFX_LGREEN);
        gfx_fill_rect(x + 4, y + 11, 7, 4, GFX_WHITE);
        break;
    default: /* CDE_START_ICON_APP / PROGRAM */
        gfx_fill_rect(x + 1, y + 2, 14, 12, GFX_LBLUE);
        gfx_rect(x + 1, y + 2, 14, 12, GFX_BLACK);
        gfx_fill_rect(x + 1, y + 2, 14, 3, GFX_BLUE);
        gfx_fill_rect(x + 4, y + 7, 3, 3, GFX_YELLOW);
        gfx_fill_rect(x + 9, y + 7, 3, 3, GFX_GREEN);
        gfx_fill_rect(x + 4, y + 11, 3, 1, GFX_WHITE);
        break;
    }
}

static void paint_start_avatar(int x, int y, int s) {
    if (gfx_bpp() == 32) {
        px_round_rect(x, y, s, s, 4, ARGB(255, 86, 150, 208));
        px_fill(x + 2, y + 2, s - 4, 2, ARGB(110, 255, 255, 255));
    } else {
        gfx_fill_rect(x, y, s, s, GFX_LBLUE);
        gfx_rect(x, y, s, s, GFX_WHITE);
    }
    int cx = x + s / 2, cy = y + s / 2;
    /* sunflower over the blue tile (reference avatar mood) */
    gfx_fill_circle(cx, cy - 4, 3, GFX_YELLOW);
    gfx_fill_circle(cx - 4, cy - 1, 3, GFX_YELLOW);
    gfx_fill_circle(cx + 4, cy - 1, 3, GFX_YELLOW);
    gfx_fill_circle(cx - 3, cy + 4, 3, GFX_YELLOW);
    gfx_fill_circle(cx + 3, cy + 4, 3, GFX_YELLOW);
    gfx_fill_circle(cx, cy + 1, 3, GFX_BROWN);
    gfx_fill_circle(cx, cy + 1, 1, GFX_LRED);
    gfx_fill_rect(cx + 5, cy + 6, 4, 2, GFX_GREEN);
}

static void paint_startmenu(void) {
    if (!startm.open) return;
    if (start_total() <= 0) return;
    start_geo_t g;
    start_geo(&g);
    int x = g.x, y = g.y, w = g.w, h = g.h, lw = g.lw, rw = g.rw;
    int rx = x + lw;
    int b32 = (gfx_bpp() == 32);

    /* drop shadow + outer glass / palette frame */
    gfx_fill_rect(x + 2, y + 2, w, h, GFX_DARKGREY);
    if (b32) {
        px_round_rect(x, y, w, h, 6, ARGB(235, 24, 52, 88));
        gfx_fill_rect(x + 1, y + 1, lw, h - 2, GFX_WHITE);
        px_glass_rect(rx, y + 1, rw - 1, h - 2, 0x2E6EA6u, 150);
        px_fill(x, y + 1, w, 1, ARGB(170, 255, 255, 255));
        px_fill(x + 1, y, w - 2, 1, ARGB(210, 130, 185, 235));
        px_fill(rx - 1, y + 2, 1, h - 4, ARGB(90, 0, 30, 60));
    } else {
        box_rect(x, y, w, h, GFX_GREY, 1);
        gfx_fill_rect(x + 1, y + 1, lw, h - 2, GFX_WHITE);
        gfx_fill_rect(rx, y + 1, rw - 1, h - 2, GFX_BLUE);
        gfx_vline(rx - 1, y + 2, h - 4, GFX_DARKGREY);
    }

    /* left column: pinned programs */
    for (int i = 0; i < startm.n; i++) {
        int iy = g.top + i * g.ih;
        if (iy + g.ih > g.search_y) break;
        int fl = startm.it[i].flags;
        if (fl & CDE_MENU_SEP) {
            gfx_hline(x + 8, iy + g.ih / 2, lw - 16, GFX_DARKGREY);
            continue;
        }
        int hot = (startm.hover == i) && !(fl & CDE_MENU_DISABLED);
        if (hot) {
            if (b32)
                px_round_rect(x + 3, iy, lw - 6, g.ih - 1, 4,
                              ARGB(235, 204, 230, 251));
            else
                gfx_fill_rect(x + 3, iy, lw - 6, g.ih - 1, GFX_LBLUE);
        }
        uint8_t col = (fl & CDE_MENU_DISABLED) ? GFX_DARKGREY : GFX_BLACK;
        int icon_y = iy + (g.ih - 1 - 16) / 2;
        paint_start_icon(x + 8, icon_y, startm.it[i].icon, hot);
        menu_label(x + 29, iy + (g.ih - 1 - GFX_GLYPH_H) / 2, lw - 34, col,
                   startm.it[i].label);
    }

    /* left column: All programs row */
    if (startm.programs_used) {
        int hy = g.prog_y;
        int hot = (startm.hover == startm.n);
        gfx_hline(x + 8, hy - 3, lw - 16, GFX_DARKGREY);
        if (hot) {
            if (b32)
                px_round_rect(x + 3, hy, lw - 6, g.prog_h, 4,
                              ARGB(235, 204, 230, 251));
            else
                gfx_fill_rect(x + 3, hy, lw - 6, g.prog_h, GFX_LBLUE);
        }
        int ax = x + 9, ay = hy + g.prog_h / 2;
        for (int k = 0; k < 4; k++)
            gfx_vline(ax + k, ay - (3 - k), 2 * (3 - k) + 1, GFX_BLACK);
        menu_label(x + 18, hy + (g.prog_h - GFX_GLYPH_H) / 2, lw - 22,
                   GFX_BLACK, startm.programs);
    }

    /* left column: search field */
    {
        int sx = x + 4, sy = g.search_y, sw = lw - 8;
        gfx_fill_rect(sx, sy, sw, g.search_h, GFX_WHITE);
        gfx_rect(sx, sy, sw, g.search_h, GFX_DARKGREY);
        const char *hint = startm.search[0] ? startm.search
                                            : "Search programs and files";
        text_clip(sx + 5, sy + (g.search_h - GFX_GLYPH_H) / 2, sw - 22,
                  GFX_DARKGREY, hint);
        int mcx = sx + sw - 9, mcy = sy + 5;
        gfx_circle(mcx, mcy, 2, GFX_BLUE);
        gfx_line(mcx + 2, mcy + 2, mcx + 4, mcy + 4, GFX_BLUE);
    }

    /* right glass column: avatar + user name */
    paint_start_avatar(rx + 6, y + 7, 20);
    text_clip(rx + 30, y + 13, rw - 34, GFX_WHITE,
              startm.user[0] ? startm.user : "user");
    if (b32) px_fill(rx + 6, y + 31, rw - 12, 1, ARGB(70, 255, 255, 255));

    /* right column: places */
    int base = start_side_base();
    for (int i = 0; i < g.side_shown; i++) {
        int iy = g.side_y0 + i * g.side_h;
        int fl = startm.side[i].flags;
        int hot = (startm.hover == base + i) && !(fl & CDE_MENU_DISABLED);
        if (hot) {
            if (b32)
                px_round_rect(rx + 4, iy, rw - 8, g.side_h - 1, 4,
                              ARGB(95, 255, 255, 255));
            else
                gfx_fill_rect(rx + 4, iy, rw - 8, g.side_h - 1, GFX_LBLUE);
        }
        uint8_t col = (fl & CDE_MENU_DISABLED) ? GFX_GREY : GFX_WHITE;
        menu_label(rx + 9, iy + (g.side_h - GFX_GLYPH_H) / 2, rw - 14, col,
                   startm.side[i].label);
    }

    /* right column: Shut down button */
    if (startm.shutdown_used) {
        int sx = rx + 6, sy = g.shut_y, sw = rw - 12, sh = g.shut_h;
        int hot = (startm.hover == start_shutdown_idx());
        if (b32)
            px_round_rect(sx, sy, sw, sh, 4,
                          hot ? ARGB(235, 165, 205, 242)
                              : ARGB(205, 82, 122, 168));
        else
            box_rect(sx, sy, sw, sh, hot ? GFX_LBLUE : GFX_GREY, 0);
        int pcx = sx + 8, pcy = sy + sh / 2;
        gfx_fill_circle(pcx, pcy, 3, GFX_LRED);
        gfx_vline(pcx, pcy - 3, 3, GFX_WHITE);
        menu_label(sx + 15, sy + (sh - GFX_GLYPH_H) / 2, sw - 18, GFX_WHITE,
                   startm.shutdown);
    }
}

static int start_item_at(int mx, int my) {
    if (!startm.open) return -1;
    start_geo_t g;
    start_geo(&g);
    if (mx < g.x || mx >= g.x + g.w || my < g.y || my >= g.y + g.h)
        return -1;
    if (mx < g.x + g.lw) {
        for (int i = 0; i < startm.n; i++) {
            int iy = g.top + i * g.ih;
            if (iy + g.ih > g.search_y) break;
            if (my >= iy && my < iy + g.ih - 1) {
                int fl = startm.it[i].flags;
                if (fl & (CDE_MENU_SEP | CDE_MENU_DISABLED)) return -2;
                return i;
            }
        }
        if (startm.programs_used && my >= g.prog_y &&
            my < g.prog_y + g.prog_h)
            return startm.n;
        return -1;
    }
    int rx = g.x + g.lw;
    int base = start_side_base();
    for (int i = 0; i < g.side_shown; i++) {
        int iy = g.side_y0 + i * g.side_h;
        if (my >= iy && my < iy + g.side_h - 1 &&
            mx >= rx + 2 && mx < g.x + g.w - 2) {
            int fl = startm.side[i].flags;
            if (fl & (CDE_MENU_SEP | CDE_MENU_DISABLED)) return -2;
            return base + i;
        }
    }
    if (startm.shutdown_used && my >= g.shut_y &&
        my < g.shut_y + g.shut_h && mx >= rx + 4 && mx < g.x + g.w - 4)
        return start_shutdown_idx();
    return -1;
}

static int start_first_item(void) {
    int total = start_total();
    for (int i = 0; i < total; i++)
        if (start_vir_enabled(i)) return i;
    return -1;
}

static void start_toggle(int on) {
    if (on && !startm.enabled) on = 0;
    if (on && start_first_item() < 0) on = 0;
    if (startm.open == on) return;
    startm.open = on;
    startm.hover = on ? start_first_item() : -1;
    screen_dirty = 1;
    push_simple(CDE_EVT_START, -1, 0, 0, 0, 0, on);
}

static int start_virt_tag(int idx) {
    int n = startm.n;
    if (idx < 0) return 0;
    if (idx < n) return startm.it[idx].tag;
    idx -= n;
    if (startm.programs_used) {
        if (idx == 0) return startm.programs_tag;
        idx--;
    }
    if (idx < startm.rn) return startm.side[idx].tag;
    return startm.shutdown_tag;
}

static void start_activate(int idx) {
    if (!start_vir_enabled(idx)) return;
    int tag = start_virt_tag(idx);
    startm.open = 0;
    startm.hover = -1;
    screen_dirty = 1;
    push_simple(CDE_EVT_MENU, -1, tag, 0, 0, 0, idx);
}

/* ---- desktop chrome ------------------------------------------------- */

/* Taskbar label selected by the fold preference:
 *   FULL   - complete title, clipped by text_clip to the button
 *   SHORT  - fold a long title to its first word + ".." so more buttons fit
 *   NUMBER - just "#<slot>", the most compact form. */
static void taskbar_label(const cde_win_t *w, char *out, int max) {
    const char *t = w->title[0] ? w->title : "window";
    if (pref_taskbar_fold == CDE_FOLD_NUMBER) {
        out[0] = '#';
        c_uint(out + 1, (int)(w - wins) + 1, max - 1);
        return;
    }
    if (pref_taskbar_fold == CDE_FOLD_SHORT) {
        int i = 0;
        while (t[i] && t[i] != ' ' && i < max - 3) { out[i] = t[i]; i++; }
        if (t[i]) { out[i++] = '.'; out[i++] = '.'; }
        out[i] = 0;
        return;
    }
    c_cpy(out, t, max);
}

static void paint_taskbar(void) {
    int y = GFX_H - TASKBAR_H;
    int glass = (gfx_bpp() == 32);
    if (glass) {
        /* Aero glass taskbar: translucent blue gradient over the wallpaper */
        for (int r2 = 0; r2 < TASKBAR_H; r2++) {
            int t = (TASKBAR_H > 1) ? (r2 * 100) / (TASKBAR_H - 1) : 0;
            int rr = 78 - (t * 46) / 100;
            int gg = 120 - (t * 72) / 100;
            int bb = 178 - (t * 110) / 100;
            int aa = 205 - (t * 50) / 100;
            px_fill(0, y + r2, GFX_W, 1, ARGB(aa, rr, gg, bb));
        }
        px_fill(0, y, GFX_W, 1, ARGB(160, 220, 235, 255));
    } else {
        gfx_fill_rect(0, y, GFX_W, TASKBAR_H, GFX_GREY);
        gfx_hline(0, y, GFX_W, GFX_WHITE);
        gfx_hline(0, y + 1, GFX_W, GFX_DARKGREY);
    }

    /* Start button: Win95 look -- four-colour flag plus the label */
    const char *sl = startm.enabled && startm.label[0] ? startm.label : "CDE";
    start_w = c_len(sl) * GFX_GLYPH_W + 22;
    if (start_w < 40) start_w = 40;
    if (glass) {
        px_round_rect(2, y + 2, start_w, 12, 4,
                      startm.open ? ARGB(225, 95, 150, 220) : ARGB(185, 50, 95, 155));
    } else {
        box_rect(2, y + 2, start_w, 12, GFX_GREY, startm.open ? 0 : 1);
    }
    gfx_fill_rect(5, y + 4, 3, 3, GFX_RED);
    gfx_fill_rect(8, y + 4, 3, 3, GFX_GREEN);
    gfx_fill_rect(5, y + 8, 3, 3, GFX_BLUE);
    gfx_fill_rect(8, y + 8, 3, 3, GFX_YELLOW);
    gfx_text(16, y + 5, glass ? GFX_WHITE : GFX_BLACK, sl);

    /* Pinned launchers from /etc/taskbar/*.cl (API 2.29).  Compact icon
     * buttons sit right of Start; label is the hover/tooltip text. */
    int bx = start_w + 6;
    for (int i = 0; i < tblaunch.n; i++) {
        taskbar_launcher_t *ln = &tblaunch.it[i];
        int lw = 18;
        if (bx + lw > GFX_W - 54) break;    /* leave room for clock */
        ln->x = bx;
        ln->w = lw;
        if (glass)
            px_round_rect(bx, y + 2, lw, 12, 4, ARGB(150, 55, 95, 155));
        else
            box_rect(bx, y + 2, lw, 12, GFX_GREY, 0);
        paint_start_icon(bx + 1, y + 1, ln->icon, 0);
        bx += lw + 2;
    }

    /* one button per window: sunken when it is the active window.  Widths
     * are shared out so every window keeps a button on a 320px taskbar. */
    int clock_x = GFX_W - 48;
    int nwin = 0;
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        table_x[i] = -1;
        table_w[i] = 0;
        /* Windows a hosted program created live inside their host window;
         * giving them their own taskbar button produced stale/duplicate
         * entries ("System Font" next to "fontset.ce") that lingered after
         * the program exited.  Only top-level windows get a button. */
        if (wins[i].used && !wins[i].guest) nwin++;
    }
    /* One equal-width button per window.  The old code divided the free
     * space by the *remaining* count and skipped buttons narrower than 24;
     * because the count fell each iteration, later windows got wide buttons
     * while early ones (including a minimised window the user needs to
     * restore) got none at all.  A shared width clamped to a clickable
     * minimum keeps every window reachable; taskbar_label() + text_clip()
     * abbreviate the caption to fit. */
    int space = clock_x - 4 - bx;
    int bw = nwin > 0 ? space / nwin - 2 : 0;
    if (bw > 72) bw = 72;
    if (bw < 18) bw = 18;               /* always clickable (a few glyphs) */
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        if (!wins[i].used || wins[i].guest) continue;
        table_x[i] = bx;
        table_w[i] = bw;
        int active = wins[i].focused && !wins[i].minimized;
        if (glass) {
            px_round_rect(bx, y + 2, bw, 12, 4,
                          active ? ARGB(225, 95, 155, 225)
                                 : (wins[i].minimized ? ARGB(130, 45, 65, 110)
                                                      : ARGB(165, 60, 100, 160)));
        } else {
            uint8_t fill = wins[i].minimized ? GFX_GREY : GFX_LBLUE;
            box_rect(bx, y + 2, bw, 12, fill, !active);
        }
        char lbl[32];
        taskbar_label(&wins[i], lbl, sizeof(lbl));
        text_clip(bx + 4, y + 5, bw - 6, glass ? GFX_WHITE : GFX_BLACK, lbl);
        bx += bw + 2;
    }

    /* clock in a sunken box (wide enough for the 5-glyph time: 40 px) */
    if (glass) {
        px_round_rect(clock_x, y + 2, 46, 12, 4, ARGB(160, 40, 70, 115));
    } else {
        box_rect(clock_x, y + 2, 46, 12, GFX_GREY, 0);
    }
    gfx_text(clock_x + 3, y + 5, glass ? GFX_WHITE : GFX_BLACK, cde_time_text());
}

static void compose(void) {
    cur_visible = 0;              /* the whole desktop is repainted */

    /* A hosted program owns a 320x200 desktop of its own.  Everything it
     * creates -- desktop buttons, lists, its own windows -- is drawn into
     * the guest surface at its own coordinates, and only then is that
     * surface scaled into the host window.  Drawing them straight onto the
     * screen (which is what the first version did) put them at unwarped
     * coordinates outside the window, so a program using cde_button() or
     * cde_win_create() looked like it "was not scaled at all". */
    if (guest_mode && guest_host >= 0 && guest_fb) {
        /* The program's own pixels are already in guest_fb.  Never clear
         * that surface here: a program that paints its scene with gfx_*
         * would come up as a blank grey window with only its buttons left.
         * Only the chrome layer is rebuilt, every frame. */
        if (guest_ovl) {
            int sc = gfx_scale();
            uint32_t n = (uint32_t)GFX_W * sc * (uint32_t)GFX_H * sc;
            for (uint32_t i = 0; i < n; i++) guest_ovl[i] = GUEST_KEY;
        }
        int gl = guest_layer_begin(1);
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].guest && widgets[i].win < 0) paint_widget(&widgets[i]);
        for (int z = 1; z <= win_topz; z++)
            for (int i = 0; i < CDE_MAX_WINS; i++)
                if (wins[i].used && wins[i].guest && wins[i].z == z &&
                    !wins[i].minimized)
                    paint_win_frame(&wins[i]);
        for (int i = 0; i < CDE_MAX_WINS; i++)
            if (wins[i].used && wins[i].guest && !wins[i].minimized &&
                wins[i].open_menu >= 0)
                paint_dropdown(&wins[i]);
        guest_layer_end(gl);
        gfx_set_base(0, 0, 0);    /* back to the real screen */
        guest_paint();            /* scale the surface into the host buffer */
    }

    paint_desktop_bg();
    paint_icons();
    for (int i = 0; i < widget_n; i++)
        if (!widgets[i].guest && widgets[i].win < 0) paint_widget(&widgets[i]);
    for (int z = 1; z <= win_topz; z++)
        for (int i = 0; i < CDE_MAX_WINS; i++)
            if (wins[i].used && !wins[i].guest && wins[i].z == z && !wins[i].minimized)
                paint_win_frame(&wins[i]);
    for (int i = 0; i < CDE_MAX_WINS; i++)
        if (wins[i].used && !wins[i].guest && !wins[i].minimized &&
            wins[i].open_menu >= 0)
            paint_dropdown(&wins[i]);
    /* The taskbar is always on top: a window that hangs off the bottom edge
     * must not paint over the Start button or the window buttons. */
    paint_taskbar();
    paint_startmenu();            /* the shell menu floats above everything */
    paint_popup();                /* a context menu is above even that */
    screen_dirty = 0;
}

/* ---- cursor: save-under --------------------------------------------- */

#define CUR_W 10
#define CUR_H 14
static const uint16_t cursor_art[13] = {
    0x001, 0x003, 0x007, 0x00F, 0x01F, 0x03F, 0x07F,
    0x007, 0x005, 0x00B, 0x011, 0x000, 0x000
};
/* Snapshot storage is at physical resolution: CUR_W/H are logical, gscale
 * is at most 2, so allow 2x in each dimension (see gfx_snapshot_rgb). */
static uint32_t cur_bg[CUR_H * 2][CUR_W * 2];
static int cur_x, cur_y;

static void cursor_hide(void) {
    if (!cur_visible) return;
    gfx_bitmap_rgb(cur_x, cur_y, CUR_W, CUR_H, &cur_bg[0][0]);
    cur_visible = 0;
}

static void cursor_show(void) {
    int cx = mouse_x(), cy = mouse_y();
    cur_x = cx - 1; cur_y = cy - 1;
    gfx_snapshot_rgb(cur_x, cur_y, CUR_W, CUR_H, &cur_bg[0][0]);
    cur_visible = 1;
    for (int r = 0; r < 13; r++) {
        uint16_t bits = cursor_art[r];
        for (int c = 0; c < 9; c++)
            if (bits & (1 << c))
                gfx_fill_rect(cx + c - 1, cy + r - 1, 3, 3, GFX_BLACK);
    }
    for (int r = 0; r < 13; r++) {
        uint16_t bits = cursor_art[r];
        for (int c = 0; c < 9; c++)
            if (bits & (1 << c)) gfx_pixel(cx + c, cy + r, GFX_WHITE);
    }
}

/* ---- window geometry / hit testing ---------------------------------- */

#define PART_NONE     0
#define PART_CLIENT   1
#define PART_TITLE    2
#define PART_CLOSE    3
#define PART_MAX      4
#define PART_MIN      5
#define PART_GRIP     6
#define PART_MENUBAR  7
#define PART_DROPDOWN 8

/* While a hosted program runs, the host window must not swallow the clicks
 * that land on its client area: those belong to the guest's own controls,
 * addressed in the guest's 320x200 space.  The window is skipped in hit
 * testing for exactly that case (its frame stays live so it can still be
 * dragged and resized). */
static int hit_ignore_win = -1;
static int hit_skip_guest = 0;      /* guest windows live in guest coords */

static int win_part_at(int mx, int my, int *menu_index) {
    if (menu_index) *menu_index = -1;

    /* An open drop-down is checked first and independently of its owner's
     * frame: the popup may extend past the window (and over other windows). */
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        cde_win_t *w = &wins[i];
        if (i == hit_ignore_win) continue;
        if (hit_skip_guest && w->guest) continue;
        if (!w->used || w->minimized || w->open_menu < 0) continue;
        int dx, dy, mw, mh;
        dropdown_rect(w, &dx, &dy, &mw, &mh);
        if (mx >= dx && mx < dx + mw && my >= dy && my < dy + mh) {
            if (menu_index) *menu_index = w->open_menu;
            return PART_DROPDOWN;
        }
    }

    for (int z = win_topz; z >= 1; z--) {
        for (int i = 0; i < CDE_MAX_WINS; i++) {
            cde_win_t *w = &wins[i];
            if (i == hit_ignore_win) continue;
            if (hit_skip_guest && w->guest) continue;
            if (!w->used || w->minimized || w->z != z) continue;
            int fw = win_fw(w), fh = win_fh(w);
            if (mx < w->x || mx >= w->x + fw || my < w->y || my >= w->y + fh)
                continue;

            /* caption buttons */
            int bx = w->x + fw - 2 - CAP_BTN;
            if (mx >= bx && mx < bx + CAP_BTN && my >= w->y + 2 &&
                my < w->y + 2 + CAP_BTN) return PART_CLOSE;
            bx -= CAP_BTN + 1;
            if (mx >= bx && mx < bx + CAP_BTN && my >= w->y + 2 &&
                my < w->y + 2 + CAP_BTN) return PART_MAX;
            bx -= CAP_BTN + 1;
            if (mx >= bx && mx < bx + CAP_BTN && my >= w->y + 2 &&
                my < w->y + 2 + CAP_BTN) return PART_MIN;

            /* resize grip */
            if (mx >= w->x + fw - 9 && my >= w->y + fh - 9) return PART_GRIP;

            /* menu bar */
            if (w->menu_n) {
                int my0 = w->y + 1 + TITLE_H;
                if (my >= my0 && my < my0 + MENU_H) {
                    for (int k = 0; k < w->menu_n; k++) {
                        int tw = gfx_text_width(w->menu_t[k]) + 10;
                        int tx = menubar_title_x(w, k);
                        if (mx >= tx && mx < tx + tw) {
                            if (menu_index) *menu_index = k;
                            return PART_MENUBAR;
                        }
                    }
                    return PART_MENUBAR;
                }
            }

            /* title bar (drag) */
            if (my < w->y + 1 + TITLE_H) return PART_TITLE;

            /* client */
            return PART_CLIENT;
        }
    }
    return PART_NONE;
}

static int widget_at(int win_id, int cx, int cy, cde_widget_t **out) {
    *out = 0;
    for (int i = widget_n - 1; i >= 0; i--) {
        cde_widget_t *w = &widgets[i];
        if (w->win != win_id) continue;
        if (w->kind == 0) continue;              /* closed window's control */
        if (w->kind == CDE_W_LABEL || w->kind == CDE_W_GROUP) continue;
        if (cx >= w->x && cx < w->x + w->w &&
            cy >= w->y && cy < w->y + w->h) {
            *out = w;
            return w->id;
        }
    }
    return 0;
}

/* ---- control actions ------------------------------------------------ */

static void list_scroll_to(cde_widget_t *w, int top) {
    int rows = list_rows(w);
    int max = w->list_n > rows ? w->list_n - rows : 0;
    if (top < 0) top = 0;
    if (top > max) top = max;
    w->scroll_top = top;
}
static void list_select(cde_widget_t *w, int idx) {
    if (w->list_n <= 0) return;
    if (idx < 0) idx = 0;
    if (idx >= w->list_n) idx = w->list_n - 1;
    w->list_sel = idx;
    int rows = list_rows(w);
    if (idx < w->scroll_top) w->scroll_top = idx;
    if (idx >= w->scroll_top + rows) w->scroll_top = idx - rows + 1;
    list_scroll_to(w, w->scroll_top);
    paint_widget(w);
}

/* map a y inside a list's scroll track to a scroll_top value (thumb drag) */
static void list_scroll_drag(cde_widget_t *w, int cy) {
    int rows = list_rows(w);
    int by = w->y + 1, bh = w->h - 2;
    int track = bh - 18;
    if (track < 1) track = 1;
    int max = w->list_n - rows;
    if (max < 0) max = 0;
    int th = track * rows / (w->list_n > 0 ? w->list_n : 1);
    if (th < 8) th = 8;
    if (th > track) th = track;
    int span = track - th;
    /* keep the thumb centred under the pointer; use the same span as the
     * painter so dragging and drawing agree after a window resize */
    int rel = cy - (by + 9) - th / 2;
    if (rel < 0) rel = 0;
    if (rel > span) rel = span;
    int top = (span > 0) ? rel * max / span : 0;
    list_scroll_to(w, top);
    paint_widget(w);
}

static void edit_changed(cde_widget_t *w, int mx, int my, int bt) {
    paint_widget(w);
    push_simple(CDE_EVT_EDIT_CHANGED, w->id, w->tag, mx, my, bt, w->text_len);
}

static void edit_insert(cde_widget_t *w, char ch, int mx, int my, int bt) {
    if (w->text_len >= w->maxlen - 1) return;
    if (w->caret < 0) w->caret = 0;
    if (w->caret > w->text_len) w->caret = w->text_len;
    for (int i = w->text_len; i > w->caret; i--) w->text[i] = w->text[i - 1];
    w->text[w->caret++] = ch;
    w->text_len++;
    w->text[w->text_len] = 0;
    edit_changed(w, mx, my, bt);
}

static void edit_key(cde_widget_t *w, int k, int mx, int my, int bt) {
    /* A prefilled box (rename / Save As) behaves like selected text: the
     * first character typed replaces the default instead of being appended
     * to it, while arrows and Backspace keep the default for editing. */
    if (w->fresh) {
        w->fresh = 0;
        if (k >= 32 && k < 127) {
            w->text[0] = 0;
            w->text_len = 0;
            w->caret = 0;
        }
    }
    if (k == '\b' || k == KB_DEL) {
        if (w->text_len == 0) return;
        int at = (k == '\b') ? w->caret - 1 : w->caret;
        if (at < 0 || at >= w->text_len) return;
        for (int i = at; i < w->text_len - 1; i++) w->text[i] = w->text[i + 1];
        w->text_len--;
        w->text[w->text_len] = 0;
        if (k == '\b' && w->caret > 0) w->caret--;
        edit_changed(w, mx, my, bt);
    } else if (k == KB_LEFT) {
        if (w->caret > 0) w->caret--;
        paint_widget(w);
    } else if (k == KB_RIGHT) {
        if (w->caret < w->text_len) w->caret++;
        paint_widget(w);
    } else if (k == KB_HOME) {
        w->caret = 0; paint_widget(w);
    } else if (k == KB_END) {
        w->caret = w->text_len; paint_widget(w);
    } else if (k >= 32 && k < 127) {
        edit_insert(w, (char)k, mx, my, bt);
    }
}

/* cycle keyboard focus inside the focused window (or desktop widgets) */
static void focus_cycle(void) {
    int owner = -1;                 /* desktop widgets */
    int fw = focused_win();
    if (fw >= 0) owner = fw;
    int ids[CDE_MAX_WIDGETS], n = 0;
    for (int i = 0; i < widget_n; i++) {
        cde_widget_t *w = &widgets[i];
        if (w->win != owner) continue;
        if (w->kind == CDE_W_BUTTON || w->kind == CDE_W_CHECK ||
            w->kind == CDE_W_RADIO || w->kind == CDE_W_EDIT ||
            w->kind == CDE_W_LIST)
            ids[n++] = w->id;
    }
    if (n == 0) return;
    int idx = -1;
    for (int i = 0; i < n; i++) if (ids[i] == focus_widget) idx = i;
    int old = focus_widget;
    focus_widget = ids[(idx + 1) % n];
    if (old) { cde_widget_t *w = 0; for (int i = 0; i < widget_n; i++) if (widgets[i].id == old) w = &widgets[i]; if (w) paint_widget(w); }
    { cde_widget_t *w = 0; for (int i = 0; i < widget_n; i++) if (widgets[i].id == focus_widget) w = &widgets[i]; if (w) paint_widget(w); }
}

/* ---- public core API ------------------------------------------------ */

void cde_wins_free_all(void) {
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        if (wins[i].used && wins[i].buf) kfree(wins[i].buf);
        wins[i].used = 0;
        wins[i].buf = 0;
    }
    drag_mode = DRAG_NONE;
    drag_win = -1;
    win_topz = 0;
}

int cde_is_active(void) { return cde_active; }

int cde_enter(const char *title) {
    /* A hosted guest program calls cde_enter() too, but the desktop it is
     * running on belongs to the host: keep every window and widget intact
     * and hand the guest its own surface instead. */
    if (guest_mode) {
        ev_head = ev_tail = ev_count = 0;
        prev_buttons = 0;
        press_widget = -1;
        focus_widget = 0;
        g_hover_widget = 0;
        g_hover_taskbtn = -1;
        startm.open = 0;
        c_cpy(cde_title, title ? title : "", sizeof(cde_title));
        if (!guest_fb) return 0;
        {
            int gs = gfx_scale();
            uint32_t n = (uint32_t)GFX_W * gs * (uint32_t)GFX_H * gs;
            for (uint32_t i = 0; i < n; i++) guest_fb[i] = GFX_GREY;
            if (guest_ovl)
                for (uint32_t i = 0; i < n; i++) guest_ovl[i] = GUEST_KEY;
        }
        gfx_set_base(guest_fb, GFX_W, GFX_H);
        guest_win_depth = 0;
        guest_layer_depth = 0;
        return 1;
    }
    widget_n = 0;
    next_id = 1;
    cde_wins_free_all();
    ev_head = ev_tail = ev_count = 0;
    prev_buttons = 0;
    press_widget = -1;
    focus_widget = 0;
    g_hover_widget = 0;
    g_hover_taskbtn = -1;
    /* fresh desktop shell state: the app re-registers its own objects */
    icon_n = 0;
    for (int i = 0; i < CDE_MAX_ICONS; i++) icons[i].used = 0;
    startm.enabled = 1;
    startm.open = 0;
    startm.hover = -1;
    startm.n = 0;
    startm.rn = 0;
    startm.programs_used = 0;
    startm.shutdown_used = 0;
    c_cpy(startm.user, "user", sizeof(startm.user));
    c_cpy(startm.programs, "All programs", sizeof(startm.programs));
    c_cpy(startm.shutdown, "Shut down", sizeof(startm.shutdown));
    c_cpy(startm.search, "Search programs and files", sizeof(startm.search));
    c_cpy(startm.label, "Start", sizeof(startm.label));
    desk_bg = (uint8_t)pref_desk_color;
    c_cpy(cde_title, title ? title : "", sizeof(cde_title));

    if (!gfx_enter_mode13h()) {
        cde_active = 1;
        cde_failed = 1;
        return 0;
    }
    mouse_init();
    cde_active = 1;
    cde_redraw();
    return 1;
}

void cde_exit(void) {
    /* the guest's teardown belongs to the host (cde_guest_end) */
    if (guest_mode) return;
    cde_active = 0;
    cde_failed = 0;
    cde_wins_free_all();
    cur_visible = 0;
    if (gfx_active()) gfx_restore_text();
}

void cde_redraw(void) {
    guest_tgt_screen();
    compose();
    cursor_show();
    gfx_flush();
    guest_tgt_base();
}

/* ---- window creation / management ---------------------------------- */

int cde_win_create(int x, int y, int cw, int ch, const char *title, int tag) {
    if (!cde_active) return -1;
    win_fit_size(&cw, &ch);

    int slot = -1;
    for (int i = 0; i < CDE_MAX_WINS; i++)
        if (!wins[i].used) { slot = i; break; }
    if (slot < 0) return -1;

    uint32_t bytes = (uint32_t)cw * gfx_scale() * ch * gfx_scale();
    uint8_t *buf = (uint8_t *)kmalloc(bytes);
    if (!buf) return -1;

    cde_win_t *w = &wins[slot];
    for (uint32_t i = 0; i < sizeof(*w); i++) ((uint8_t *)w)[i] = 0;
    w->used = 1; w->x = x; w->y = y; w->cw = cw; w->ch = ch;
    w->buf = buf; w->tag = tag; w->z = ++win_topz;
    w->focused = 1; w->open_menu = -1; w->hover_item = -1;
    w->guest = guest_mode ? 1 : 0;
    c_cpy(w->title, title ? title : "", sizeof(w->title));
    for (int i = 0; i < CDE_MAX_WINS; i++)
        if (i != slot) wins[i].focused = 0;

    /* the shared clamp only insists that part of the caption stays on
     * screen, so an app may create a window that is already half off it */
    win_clamp(w);

    gfx_set_target(buf, cw, ch);
    gfx_clear(GFX_WHITE);
    gfx_end_target();
    return slot;
}

void cde_win_close(int id) {
    cde_win_t *w = win_by_id(id);
    if (!w) return;
    /* The guest's window is gone (it closed it, or the user did): the
     * program has nowhere to draw any more, so tell it to quit instead of
     * letting it run headless while the desktop waits in guest_pump(). */
    if (guest_mode && id == guest_host) {
        guest_host = -1;
        guest_quit = 1;
    }
    if (w->buf) kfree(w->buf);
    w->buf = 0;
    w->used = 0;
    focus_topmost(id);
    /* drop this window's controls so their ids cannot be hit again */
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].win == id) widgets[i].kind = 0;
    if (drag_win == id) { drag_mode = DRAG_NONE; drag_win = -1; }
    /* A window can be closed while a button is held down or a list scroll
     * bar is being dragged (e.g. the app closes itself from MOUSE_DOWN).
     * Those two latches hold widget ids; if left set, the release branch in
     * cde_poll_event finds the now-dead widget (kind==0), dereferences its
     * win through win_by_id() -> NULL and passes it to win_cx(), a kernel
     * NULL-pointer fault.  Clear them whenever their owner is gone. */
    if (press_widget >= 0) {
        cde_widget_t *pw = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == press_widget) pw = &widgets[i];
        if (!pw || pw->kind == 0 || pw->win == id) press_widget = -1;
    }
    if (scroll_drag >= 0) {
        cde_widget_t *sd = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == scroll_drag) sd = &widgets[i];
        if (!sd || sd->kind == 0 || sd->win == id) scroll_drag = -1;
    }
    screen_dirty = 1;
    if (focus_widget) {
        cde_widget_t *f = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == focus_widget) f = &widgets[i];
        if (!f || f->kind == 0) focus_widget = 0;
    }
}

/* A window no longer has to fit inside the screen.  As in Win32 it may hang
 * off any edge as long as a strip of its caption stays inside the work
 * area, so the user can grab it and drag it back. */
#define CAP_KEEP     24     /* horizontal px of caption kept on screen */
#define CAP_VISIBLE   6     /* vertical px of caption kept on screen */
static void win_clamp(cde_win_t *w) {
    int fw = win_fw(w);
    if (w->x > GFX_W - CAP_KEEP) w->x = GFX_W - CAP_KEEP;
    if (w->x < CAP_KEEP - fw)    w->x = CAP_KEEP - fw;
    /* caption band is [y+1, y+1+TITLE_H): keep CAP_VISIBLE px of it
     * overlapping [0, WORK_H), even if the rest of the window is outside */
    if (w->y > WORK_H - CAP_VISIBLE) w->y = WORK_H - CAP_VISIBLE;
    if (w->y < CAP_VISIBLE - (1 + TITLE_H))
        w->y = CAP_VISIBLE - (1 + TITLE_H);
}

void cde_win_move(int id, int x, int y) {
    cde_win_t *w = win_by_id(id);
    if (!w) return;
    w->x = x; w->y = y;
    win_clamp(w);
    screen_dirty = 1;
}

void cde_win_focus(int id) {
    cde_win_t *w = win_by_id(id);
    if (!w) return;
    w->minimized = 0;
    if (w->z != win_topz) w->z = ++win_topz;
    for (int i = 0; i < CDE_MAX_WINS; i++)
        wins[i].focused = (i == id);
    /* A guest clears the widget focus while it owns the highlight.  Give
     * this window's edit control the keys straight away (terminal input,
     * editor text area), otherwise typing appears dead until a click. */
    autofocus_edit(id);
    screen_dirty = 1;
}

int cde_win_begin(int id) {
    cde_win_t *w = win_by_id(id);
    if (!w) return 0;
    gfx_set_target(w->buf, w->cw, w->ch);
    return 1;
}

void cde_win_end(void) { gfx_end_target(); }
int  cde_win_count(void) { return win_used(); }
int  cde_win_is_maximized(int id) { cde_win_t *w = win_by_id(id); return w && w->maximized; }
int  cde_win_is_minimized(int id) { cde_win_t *w = win_by_id(id); return w && w->minimized; }
int  cde_focused_widget(void) { return focus_widget; }

/* Re-anchor a window's controls to its new client size.  The list box is
 * repainted from these dimensions, so its scroll-bar track, thumb size and
 * thumb position all follow a resize without any app-side bookkeeping. */
static void win_relayout(cde_win_t *w) {
    int wid = (int)(w - &wins[0]);
    for (int i = 0; i < widget_n; i++) {
        cde_widget_t *wd = &widgets[i];
        if (wd->win != wid || wd->kind == 0) continue;
        if (wd->x > w->cw - 4) wd->x = w->cw - 4;
        if (wd->y > w->ch - 4) wd->y = w->ch - 4;
        if (wd->follow_r) wd->w = w->cw - wd->x - wd->gap_r;
        if (wd->follow_b) wd->h = w->ch - wd->y - wd->gap_b;
        else if (wd->bottom_row) wd->y = w->ch - wd->gap_b - wd->h;
        if (wd->x < 0) wd->x = 0;
        if (wd->y < 0) wd->y = 0;
        int mw = w->cw - wd->x, mh = w->ch - wd->y;
        if (mw < 4) mw = 4;
        if (mh < 4) mh = 4;
        if (wd->w < 4) wd->w = 4;
        if (wd->h < 4) wd->h = 4;
        if (wd->w > mw) wd->w = mw;
        if (wd->h > mh) wd->h = mh;
        /* a taller list can show more rows: keep scroll_top in range */
        if (wd->kind == CDE_W_LIST) list_scroll_to(wd, wd->scroll_top);
    }
}

static int win_realloc(cde_win_t *w, int cw, int ch) {
    win_fit_size(&cw, &ch);
    uint32_t bytes = (uint32_t)cw * gfx_scale() * ch * gfx_scale();
    uint8_t *nb = (uint8_t *)kmalloc(bytes);
    if (!nb) return 0;
    if (w->buf) kfree(w->buf);
    w->buf = nb;
    w->cw = cw;
    w->ch = ch;
    screen_dirty = 1;
    gfx_set_target(nb, cw, ch);
    gfx_clear(GFX_WHITE);
    gfx_end_target();
    win_relayout(w);
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].win == (int)(w - &wins[0]) && widgets[i].kind)
            paint_widget(&widgets[i]);
    win_clamp(w);
    return 1;
}

int cde_win_resize(int id, int cw, int ch) {
    cde_win_t *w = win_by_id(id);
    if (!w) return 0;
    if (!win_realloc(w, cw, ch)) return 0;
    push_resize(id, w->tag, w->cw, w->ch, 0, 0, 0);
    return 1;
}

int cde_win_maximize(int id) {
    cde_win_t *w = win_by_id(id);
    if (!w) return 0;
    if (w->maximized) {
        /* Restore only after the old-size buffer is secured: if realloc
         * fails (out of memory) keep the maximized state intact so a second
         * attempt can retry instead of leaving a half-restored window. */
        if (!win_realloc(w, w->rcw, w->rch)) return 0;
        w->maximized = 0;
        w->x = w->rx; w->y = w->ry;
    } else {
        w->rx = w->x; w->ry = w->y; w->rcw = w->cw; w->rch = w->ch;
        int nh = WORK_H - TITLE_H - (w->menu_n ? MENU_H : 0) -
                 (w->status[0] ? STATUS_H : 0) - 2;
        if (!win_realloc(w, GFX_W - 2, nh)) return 0;
        w->x = 0; w->y = 0;
        w->maximized = 1;
    }
    win_clamp(w);
    screen_dirty = 1;
    push_resize(id, w->tag, w->cw, w->ch, 0, 0, 0);
    return 1;
}

int cde_win_minimize(int id) {
    cde_win_t *w = win_by_id(id);
    if (!w) return 0;
    w->minimized = 1;
    w->focused = 0;
    focus_topmost(id);
    screen_dirty = 1;
    if (focus_widget) {
        cde_widget_t *f = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == focus_widget) f = &widgets[i];
        if (f && f->win == id) focus_widget = 0;
    }
    push_simple(CDE_EVT_WIN_MINIMIZED, id, w->tag, 0, 0, 0, 0);
    return 1;
}

/* ---- controls: creation --------------------------------------------- */

/* Controls of a closed window are dead but still occupy their slot; reuse
 * such a slot so repeatedly opening/closing a window cannot exhaust the
 * 40-entry table. */
static int widget_slot(void) {
    for (int i = 0; i < widget_n; i++) {
        if (widgets[i].kind == 0) return i;
        if (widgets[i].win > 0 && !win_by_id(widgets[i].win)) return i;
    }
    if (widget_n < CDE_MAX_WIDGETS) return widget_n++;
    return -1;
}

/* desktop widgets use screen coordinates; window controls are client-local */
static cde_widget_t *widget_new(int win, int kind, int x, int y, int w, int h,
                                const char *label, int tag) {
    if (!cde_active) return 0;
    /* win = -1 means "desktop level".  The old test `if (win && ...)` was
     * true for -1 as well, so win_by_id(-1) returned NULL and every desktop
     * control (cde_button, cde_list, cde_label, ...) silently failed to be
     * created -- which is why a GUI program using them came up blank. */
    if (win >= 0 && !win_by_id(win)) return 0;
    int slot = widget_slot();
    if (slot < 0) return 0;
    cde_widget_t *wd = &widgets[slot];
    for (int i = 0; i < (int)sizeof(*wd); i++) ((uint8_t *)wd)[i] = 0;
    wd->kind = kind;
    wd->id = next_id++;
    wd->win = win;
    wd->guest = guest_mode ? 1 : 0;
    wd->x = x; wd->y = y; wd->w = w; wd->h = h;
    wd->tag = tag;
    /* Remember which client edges this control was glued to.  The rule is
     * deliberately geometry-based (no new API call): anything drawn flush
     * with the right edge and at least 24 px wide stretches horizontally,
     * anything flush with the bottom edge and at least 24 px tall stretches
     * vertically, and a short control near the bottom (an edit box) keeps
     * its distance from the bottom instead of being stretched. */
    if (win >= 0) {
        cde_win_t *owner = win_by_id(win);
        if (owner) {
            int gr = owner->cw - (x + w);
            int gb = owner->ch - (y + h);
            wd->gap_r = gr; wd->gap_b = gb;
            wd->follow_r = (gr <= 8 && w >= 24);
            wd->follow_b = (gb <= 40 && h >= 24);
            wd->bottom_row = (!wd->follow_b && gb <= 32 && h < 24);
        }
    }
    wd->list_sel = -1;
    wd->color = GFX_BLACK;
    wd->style = CDE_STYLE_NORMAL;
    wd->maxlen = CDE_TEXT_MAX;
    c_cpy(wd->label, label ? label : "", sizeof(wd->label));
    paint_widget(wd);
    return wd;
}

int cde_add_button(int x, int y, int w, int h, const char *label, int tag) {
    cde_widget_t *wd = widget_new(-1, CDE_W_BUTTON, x, y, w, h, label, tag);
    return wd ? wd->id : -1;
}
int cde_win_button(int win, int x, int y, int w, int h,
                   const char *label, int tag) {
    cde_widget_t *wd = widget_new(win, CDE_W_BUTTON, x, y, w, h, label, tag);
    return wd ? wd->id : -1;
}

int cde_add_list(int x, int y, int w, int h, int tag) {
    cde_widget_t *wd = widget_new(-1, CDE_W_LIST, x, y, w, h, "", tag);
    return wd ? wd->id : -1;
}
int cde_win_list(int win, int x, int y, int w, int h, int tag) {
    cde_widget_t *wd = widget_new(win, CDE_W_LIST, x, y, w, h, "", tag);
    return wd ? wd->id : -1;
}

int cde_add_label(int x, int y, const char *text, int color) {
    cde_widget_t *wd = widget_new(-1, CDE_W_LABEL, x, y,
                                  gfx_text_width(text), UI_H, text, 0);
    if (wd) wd->color = (color >= 0 && color <= 15) ? color : GFX_BLACK;
    if (wd) paint_widget(wd);
    return wd ? wd->id : -1;
}
int cde_win_label(int win, int x, int y, const char *text, int color) {
    cde_widget_t *wd = widget_new(win, CDE_W_LABEL, x, y,
                                  gfx_text_width(text), UI_H, text, 0);
    if (wd) wd->color = (color >= 0 && color <= 15) ? color : GFX_BLACK;
    if (wd) paint_widget(wd);
    return wd ? wd->id : -1;
}

int cde_add_check(int x, int y, int w, int h, const char *label,
                  int checked, int tag) {
    cde_widget_t *wd = widget_new(-1, CDE_W_CHECK, x, y, w, h, label, tag);
    if (wd) { wd->checked = checked ? 1 : 0; paint_widget(wd); }
    return wd ? wd->id : -1;
}
int cde_win_check(int win, int x, int y, int w, int h,
                  const char *label, int checked, int tag) {
    cde_widget_t *wd = widget_new(win, CDE_W_CHECK, x, y, w, h, label, tag);
    if (wd) { wd->checked = checked ? 1 : 0; paint_widget(wd); }
    return wd ? wd->id : -1;
}
int cde_win_radio(int win, int x, int y, int w, int h,
                  const char *label, int checked, int tag) {
    cde_widget_t *wd = widget_new(win, CDE_W_RADIO, x, y, w, h, label, tag);
    if (wd) { wd->checked = checked ? 1 : 0; paint_widget(wd); }
    return wd ? wd->id : -1;
}

int cde_win_edit(int win, int x, int y, int w, int h,
                 const char *text, int maxlen, int tag) {
    cde_widget_t *wd = widget_new(win, CDE_W_EDIT, x, y, w, h, "", tag);
    if (!wd) return -1;
    wd->maxlen = (maxlen > 1 && maxlen < CDE_TEXT_MAX) ? maxlen : CDE_TEXT_MAX;
    c_cpy(wd->text, text ? text : "", wd->maxlen);
    wd->text_len = c_len(wd->text);
    wd->caret = wd->text_len;
    wd->fresh = 1;         /* first typed char replaces the default text */
    paint_widget(wd);
    return wd->id;
}

int cde_win_progress(int win, int x, int y, int w, int h, int pct) {
    cde_widget_t *wd = widget_new(win, CDE_W_PROGRESS, x, y, w, h, "", 0);
    if (wd) { wd->value = pct; paint_widget(wd); }
    return wd ? wd->id : -1;
}
void cde_win_progress_value(int id, int pct) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id && widgets[i].kind == CDE_W_PROGRESS) {
            widgets[i].value = pct;
            paint_widget(&widgets[i]);
            return;
        }
}

void cde_win_group(int win, int x, int y, int w, int h, const char *label) {
    widget_new(win, CDE_W_GROUP, x, y, w, h, label, 0);
}

void cde_win_status(int win, const char *text) {
    cde_win_t *w = win_by_id(win);
    if (!w) return;
    c_cpy(w->status, text ? text : "", sizeof(w->status));
    win_clamp(w);
    screen_dirty = 1;
}

int cde_win_menubar(int win, const char *titles) {
    cde_win_t *w = win_by_id(win);
    if (!w) return -1;
    c_cpy(w->menubar, titles ? titles : "", sizeof(w->menubar));
    w->menu_n = 0;
    const char *p = w->menubar;
    while (*p && w->menu_n < 3) {
        while (*p == '|') p++;
        if (!*p) break;
        int i = 0;
        while (*p && *p != '|' && i < (int)sizeof(w->menu_t[0]) - 1)
            w->menu_t[w->menu_n][i++] = *p++;
        w->menu_t[w->menu_n][i] = 0;
        w->mi_n[w->menu_n] = 0;
        w->menu_n++;
    }
    w->open_menu = -1;
    win_clamp(w);
    screen_dirty = 1;
    return w->menu_n;
}

int cde_win_menu_item(int win, int menu, const char *label,
                      int tag, int flags) {
    cde_win_t *w = win_by_id(win);
    if (!w || menu < 0 || menu >= w->menu_n) return -1;
    if (w->mi_n[menu] >= 12) return -1;
    int i = w->mi_n[menu]++;
    c_cpy(w->mi[menu][i].label, label ? label : "", sizeof(w->mi[menu][i].label));
    w->mi[menu][i].tag = tag;
    w->mi[menu][i].flags = flags;
    return 0;
}

void cde_set_checked(int id, int v) {
    if (id <= 0 || id > CDE_MAX_WIDGETS) return;
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id &&
            (widgets[i].kind == CDE_W_CHECK || widgets[i].kind == CDE_W_RADIO)) {
            widgets[i].checked = v ? 1 : 0;
            paint_widget(&widgets[i]);
            return;
        }
}

int cde_get_checked(int id) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id) return widgets[i].checked;
    return 0;
}

int cde_get_text(int id, char *buf, int max) {
    if (!buf || max <= 0) return 0;
    for (int i = 0; i < widget_n; i++) {
        if (widgets[i].id != id || widgets[i].kind != CDE_W_EDIT) continue;
        int n = c_len(widgets[i].text);
        if (n > max - 1) n = max - 1;
        for (int k = 0; k < n; k++) buf[k] = widgets[i].text[k];
        buf[n] = 0;
        return n;
    }
    buf[0] = 0;
    return 0;
}

void cde_set_text(int id, const char *text) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id && widgets[i].kind == CDE_W_EDIT) {
            c_cpy(widgets[i].text, text ? text : "", widgets[i].maxlen);
            widgets[i].text_len = c_len(widgets[i].text);
            widgets[i].caret = widgets[i].text_len;
            paint_widget(&widgets[i]);
            return;
        }
}

/* Pick the look of one control.  CDE_STYLE_TERM turns a list into a black
 * terminal page and an edit box into a black input line; everything else
 * keeps the classic grey widgets, so the file manager is untouched. */
void cde_widget_style(int id, int style) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id) {
            widgets[i].style = (style == CDE_STYLE_TERM)
                                   ? CDE_STYLE_TERM : CDE_STYLE_NORMAL;
            paint_widget(&widgets[i]);
            return;
        }
}

/* Prompt prefix drawn at the left of a terminal edit box.  Only meaningful
 * together with CDE_STYLE_TERM; the text stays editable after it. */
void cde_set_prompt(int id, const char *text) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id && widgets[i].kind == CDE_W_EDIT) {
            c_cpy(widgets[i].label, text ? text : "",
                  sizeof(widgets[i].label));
            paint_widget(&widgets[i]);
            return;
        }
}

void cde_list_items(int id, const char **items, int n) {
    for (int i = 0; i < widget_n; i++) {
        if (widgets[i].id != id || widgets[i].kind != CDE_W_LIST) continue;
        cde_widget_t *w = &widgets[i];
        if (n < 0) n = 0;
        if (n > CDE_LIST_MAX) n = CDE_LIST_MAX;
        w->list_n = n;
        for (int k = 0; k < n; k++) w->list_items[k] = items ? items[k] : "";
        /* -1 means "no selection"; only clamp an existing one.  Terminal
         * scrollback relies on this: it scrolls to the bottom and must not
         * paint a selection bar over the first output line. */
        if (w->list_sel >= n) w->list_sel = n - 1;
        /* keep the selection visible, but never let scroll_top exceed the
         * maximum implied by the CURRENT control height (it may have been
         * resized since the items were last set) */
        list_scroll_to(w, w->list_sel >= list_rows(w)
                             ? w->list_sel - list_rows(w) + 1 : 0);
        paint_widget(w);
        return;
    }
}

/* legacy progress bar drawn straight onto the desktop */
void cde_progress(int x, int y, int w, int h, int pct) {
    if (!cde_active || w <= 2 || h <= 2) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    gfx_fill_rect(x, y, w, h, GFX_WHITE);
    int fillw = (w - 4) * pct / 100;
    if (fillw > 0) gfx_fill_rect(x + 2, y + 2, fillw, h - 4, GFX_BLUE);
    gfx_rect(x, y, w, h, GFX_BLACK);
}

/* ---- taskbar hit testing -------------------------------------------- */

static int taskbtn_at(int mx, int my) {
    int y = GFX_H - TASKBAR_H;
    if (my < y + 2 || my >= y + 14) return -1;
    for (int i = 0; i < CDE_MAX_WINS; i++)
        if (table_x[i] >= 0 && mx >= table_x[i] && mx < table_x[i] + table_w[i])
            return i;
    return -1;
}

/* index of a pinned launcher under the pointer, or -1 */
static int launcher_at(int mx, int my) {
    int y = GFX_H - TASKBAR_H;
    if (my < y + 1 || my >= y + 15) return -1;
    for (int i = 0; i < tblaunch.n; i++)
        if (tblaunch.it[i].w > 0 && mx >= tblaunch.it[i].x &&
            mx < tblaunch.it[i].x + tblaunch.it[i].w)
            return i;
    return -1;
}

static int startbtn_at(int mx, int my) {
    int y = GFX_H - TASKBAR_H;
    if (my < y + 2 || my >= y + 14) return 0;
    return mx >= 2 && mx < 2 + start_w;
}

/* ---- desktop shell API ---------------------------------------------- */

void cde_desktop_color(int color) {
    if (color < 0 || color > 15) return;
    desk_bg = (uint8_t)color;
    pref_desk_color = color;
    screen_dirty = 1;
}
int cde_get_desktop_color(void) { return pref_desk_color; }

void cde_desk_clear(void) {
    if (guest_mode) return;
    for (int i = 0; i < CDE_MAX_ICONS; i++) icons[i].used = 0;
    icon_n = 0;
    screen_dirty = 1;
}

int cde_desk_icon(int x, int y, int kind, const char *label, int tag) {
    /* a hosted guest must not repaint the host's desktop */
    if (guest_mode) return -1;
    if (!cde_active || icon_n >= CDE_MAX_ICONS) return -1;
    cde_icon_t *ic = &icons[icon_n];
    ic->used = 1;
    ic->x = x; ic->y = y;
    ic->kind = kind;
    ic->tag = tag;
    ic->id = 0x400 + icon_n;
    ic->sel = 0;
    c_cpy(ic->label, label ? label : "", sizeof(ic->label));
    icon_n++;
    screen_dirty = 1;
    return ic->id;
}

int cde_start_button(const char *label) {
    if (!cde_active) return 0;
    startm.enabled = 1;
    c_cpy(startm.label, label && *label ? label : "Start", sizeof(startm.label));
    screen_dirty = 1;
    return 0;
}

void cde_start_clear(void) {
    startm.n = 0;
    startm.rn = 0;
    startm.programs_used = 0;
    startm.shutdown_used = 0;
    startm.programs_tag = 0;
    startm.shutdown_tag = 0;
    startm.hover = -1;
    startm.open = 0;
    c_cpy(startm.user, "user", sizeof(startm.user));
    c_cpy(startm.programs, "All programs", sizeof(startm.programs));
    c_cpy(startm.shutdown, "Shut down", sizeof(startm.shutdown));
    c_cpy(startm.search, "Search programs and files", sizeof(startm.search));
    screen_dirty = 1;
}

int cde_start_item(const char *label, int tag, int flags) {
    return cde_start_item_icon(label, tag, CDE_START_ICON_APP, flags);
}

int cde_start_item_icon(const char *label, int tag, int icon, int flags) {
    if (guest_mode) return -1;
    if (startm.n >= CDE_START_MAX) return -1;
    int i = startm.n++;
    c_cpy(startm.it[i].label, label ? label : "", sizeof(startm.it[i].label));
    startm.it[i].tag = tag;
    startm.it[i].flags = flags;
    startm.it[i].icon = icon;
    screen_dirty = 1;
    return i;
}

int cde_start_side_item(const char *label, int tag, int icon, int flags) {
    if (guest_mode) return -1;
    if (startm.rn >= CDE_START_SIDE_MAX) return -1;
    int i = startm.rn++;
    c_cpy(startm.side[i].label, label ? label : "", sizeof(startm.side[i].label));
    startm.side[i].tag = tag;
    startm.side[i].flags = flags;
    startm.side[i].icon = icon;
    screen_dirty = 1;
    return i;
}

void cde_taskbar_clear(void) {
    tblaunch.n = 0;
    screen_dirty = 1;
}

int cde_taskbar_item(const char *label, int tag, int icon) {
    if (guest_mode) return -1;
    if (tblaunch.n >= CDE_TASKBAR_LAUNCH_MAX) return -1;
    int i = tblaunch.n++;
    c_cpy(tblaunch.it[i].label, label ? label : "", sizeof(tblaunch.it[i].label));
    tblaunch.it[i].tag = tag;
    tblaunch.it[i].icon = icon;
    tblaunch.it[i].x = -1;
    tblaunch.it[i].w = 0;
    screen_dirty = 1;
    return i;
}

void cde_start_user(const char *name) {
    c_cpy(startm.user, name && *name ? name : "user", sizeof(startm.user));
    screen_dirty = 1;
}

void cde_start_shutdown(const char *label, int tag) {
    c_cpy(startm.shutdown, label && *label ? label : "Shut down",
          sizeof(startm.shutdown));
    startm.shutdown_tag = tag;
    startm.shutdown_used = 1;
    screen_dirty = 1;
}

void cde_start_programs(const char *label, int tag) {
    c_cpy(startm.programs, label && *label ? label : "All programs",
          sizeof(startm.programs));
    startm.programs_tag = tag;
    startm.programs_used = 1;
    screen_dirty = 1;
}

void cde_start_search(const char *hint) {
    c_cpy(startm.search, hint && *hint ? hint : "Search programs and files",
          sizeof(startm.search));
    screen_dirty = 1;
}

int cde_focused_win(void) { return focused_win(); }

void cde_list_select(int id, int idx) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id && widgets[i].kind == CDE_W_LIST) {
            list_select(&widgets[i], idx);
            return;
        }
}

void cde_focus_widget(int id) {
    for (int i = 0; i < widget_n; i++) {
        if (widgets[i].id != id || widgets[i].kind == 0) continue;
        if (widgets[i].win >= 0) cde_win_focus(widgets[i].win);
        focus_widget = id;
        paint_widget(&widgets[i]);
        return;
    }
}

void cde_list_scroll(int id, int top) {
    for (int i = 0; i < widget_n; i++)
        if (widgets[i].id == id && widgets[i].kind == CDE_W_LIST) {
            list_scroll_to(&widgets[i], top);
            paint_widget(&widgets[i]);
            return;
        }
}

/* ---- event poll ----------------------------------------------------- */

static void handle_menu_click(cde_win_t *w, int mx, int my, int bt) {
    if (w->open_menu < 0) return;
    int n = w->mi_n[w->open_menu];
    int dx, dy, mw, mh;
    dropdown_rect(w, &dx, &dy, &mw, &mh);
    if (mx < dx || mx >= dx + mw || my < dy || my >= dy + mh) return;
    int y = dy + 2;
    for (int i = 0; i < n; i++) {
        int flags = w->mi[w->open_menu][i].flags;
        int h = (flags & CDE_MENU_SEP) ? MENU_SEP_H : MENU_ITEM_H;
        if (!(flags & CDE_MENU_SEP) && !(flags & CDE_MENU_DISABLED) &&
            my >= y && my < y + h && mx >= dx && mx < dx + mw) {
            push_simple(CDE_EVT_MENU, (int)(w - wins),
                        w->mi[w->open_menu][i].tag, mx, my, bt, i);
            w->open_menu = -1;
            w->hover_item = -1;
            screen_dirty = 1;
            return;
        }
        y += h;
    }
}

int cde_poll_event(cde_event_t *ev) {
    if (!cde_active || !ev) return 0;
    if (cde_failed) {
        cde_failed = 0;
        cde_active = 0;
        ev->type = CDE_EVT_QUIT; ev->widget = -1; ev->tag = 0;
        ev->x = ev->y = ev->buttons = ev->key = ev->index = 0;
        return 1;
    }
    if (guest_mode && guest_quit) {
        /* Only the HOSTED PROGRAM is being asked to quit.  The desktop owns
         * the host window and polls this same shared state from another
         * process; handing it CDE_EVT_QUIT made it set quit=1 and exit,
         * leaving guest_mode/guest_fb behind -- after which the shell looked
         * frozen because every later cde_enter() saw a guest already
         * attached.  The desktop just keeps dispatching; guest_pump() ends
         * the session once the program is really gone. */
        /* guest_host_pid is the HOST process (whoever called
         * cde_guest_begin), so the quit belongs to the OTHER side. */
        if (guest_host_pid > 0 && proc_current_pid() != guest_host_pid) {
            ev->type = CDE_EVT_QUIT; ev->widget = -1; ev->tag = 0;
            ev->x = ev->y = ev->buttons = ev->key = ev->index = 0;
            return 1;
        }
    }

    /* Input ownership follows the highlighted window, not merely the fact
     * that a guest process is alive.  The host window and its guest live in
     * two processes but share this CDE state, so exactly one side may poll
     * input per frame: the guest while its window is highlighted, the desktop
     * as soon as the user focuses any other window (taskbar, title bar).
     * Without this the guest kept swallowing arrow keys after the terminal
     * was highlighted and the desktop's own key handling never ran. */
    int caller_guest = guest_mode && guest_host_pid > 0 &&
                       proc_current_pid() != guest_host_pid;
    if (guest_mode) {
        int guest_focused = (guest_host >= 0 && wins[guest_host].used &&
                             wins[guest_host].focused);
        for (int i = 0; !guest_focused && i < CDE_MAX_WINS; i++)
            if (wins[i].used && wins[i].guest && wins[i].focused)
                guest_focused = 1;
        if (caller_guest != guest_focused) return 0;
    }

    guest_tgt_screen();
    mouse_poll();
    if (win_used() == 0) cursor_hide();

    int mx = mouse_x(), my = mouse_y();
    int bt = mouse_buttons();
    /* A stationary pointer must not clear the menu selection a keyboard user
     * just moved: only a real pointer movement re-asserts hit-test hover. */
    static int last_mx = -1, last_my = -1;
    int mouse_moved = (mx != last_mx || my != last_my);
    last_mx = mx; last_my = my;
    int click = (bt & CDE_BTN_LEFT) && !(prev_buttons & CDE_BTN_LEFT);
    int release = !(bt & CDE_BTN_LEFT) && (prev_buttons & CDE_BTN_LEFT);
    int rclick = (bt & CDE_BTN_RIGHT) && !(prev_buttons & CDE_BTN_RIGHT);

    /* While a hosted program runs, a click inside the host window's client
     * area belongs to the guest.  The guest addresses everything in its own
     * 320x200 space, so translate the pointer there and hide the host window
     * from hit testing; the window's frame keeps screen coordinates so it
     * can still be dragged and resized.  Only the guest polls while it runs
     * (the desktop's own loop waits in guest_pump), and guest-owned windows
     * are laid out in guest coordinates too, so they are skipped whenever the
     * pointer is on desktop territory. */
    hit_ignore_win = -1;
    hit_skip_guest = 0;
    if (guest_mode && guest_host >= 0 && wins[guest_host].used) {
        cde_win_t *hw = &wins[guest_host];
        int cx0 = win_cx(hw), cy0 = win_cy(hw);
        if (hw->cw > 0 && hw->ch > 0 &&
            mx >= cx0 && mx < cx0 + hw->cw &&
            my >= cy0 && my < cy0 + hw->ch) {
            /* guest_paint() blits the surface 1:1 in DEVICE pixels, so the
             * pointer maps straight from client pixels to guest pixels.  The
             * old inverse used here still assumed letterbox + uniform scale
             * and put the cursor on the wrong widget (click landed on a
             * different button than the arrow pointed at). */
            int px = mx - cx0, py = my - cy0;
            if (px < 0) px = 0;
            if (py < 0) py = 0;
            if (px > GFX_W - 1) px = GFX_W - 1;
            if (py > GFX_H - 1) py = GFX_H - 1;
            mx = px; my = py;
            hit_ignore_win = guest_host;
        } else {
            hit_skip_guest = 1;
        }
    }

    /* A click on another window's caption moves the highlight there, so the
     * keyboard follows the window the user actually picked.  Only the frame
     * is handled here: that window's client widgets belong to the host
     * process and must not be touched by the guest.  The next poll hands
     * input over to the desktop automatically. */
    if (caller_guest && click && hit_skip_guest) {
        int other = -1;
        for (int i = 0; i < CDE_MAX_WINS; i++) {
            cde_win_t *w = &wins[i];
            if (!w->used || w->minimized || w->guest || i == guest_host) continue;
            int fw = win_fw(w);
            if (mx >= w->x && mx < w->x + fw &&
                my >= w->y && my < w->y + 1 + TITLE_H) { other = i; break; }
        }
        if (other >= 0) {
            cde_win_focus(other);
            prev_buttons = bt;
            screen_dirty = 1;
            compose();
            cursor_show();
            gfx_flush();
            guest_tgt_base();
            return 0;
        }
    }

    /* An open context menu is modal for the mouse: it sees the click before
     * the window under it, and a click anywhere else just dismisses it. */
    if (popm.open) {
        int pi = popup_item_at(mx, my);
        if (mouse_moved && pi != popm.hover) {
            popm.hover = pi;
            screen_dirty = 1;
        }
        if (click) {
            if (pi >= 0) {
                push_simple(CDE_EVT_MENU, -1, popm.it[pi].tag, mx, my, bt, pi);
                popup_dismiss(1);
            } else {
                popup_dismiss(0);
            }
            prev_buttons = bt;
            compose();
            cursor_show();
            gfx_flush();
            guest_tgt_base();
            return ev_pop(ev);
        }
    }

    /* a right click never opens a menu-bar drop-down; it reports what is
     * under the pointer and lets the app decide what to show */
    if (rclick) {
        for (int i = 0; i < CDE_MAX_WINS; i++) wins[i].open_menu = -1;
        startm.open = 0;
        screen_dirty = 1;
    }

    /* ---- windows: chrome, menus, client ---- */
    int menu_idx = -1;
    int part = win_part_at(mx, my, &menu_idx);
    int win_id = -1;
    for (int z = win_topz; z >= 1 && win_id < 0; z--)
        for (int i = 0; i < CDE_MAX_WINS; i++) {
            /* the host window is not part of the guest's coordinate space */
            if (i == hit_ignore_win) continue;
            if (hit_skip_guest && wins[i].guest) continue;
            /* While a guest owns the machine the desktop's own windows are
             * just a picture from another address space: their controls
             * hold pointers into the desktop process (list items, labels),
             * which are unmapped here.  Hit-testing them from the guest's
             * context used to page-fault the guest the moment the pointer
             * left the program window. */
            /* Only the guest process must treat the desktop's windows as
             * untouchable pictures.  The desktop itself has to hit-test its
             * own windows again once the user gives them the focus. */
            if (caller_guest && i != guest_host && !wins[i].guest) continue;
            if (wins[i].used && !wins[i].minimized && wins[i].z == z) {
                int fw = win_fw(&wins[i]), fh = win_fh(&wins[i]);
                if (mx >= wins[i].x && mx < wins[i].x + fw &&
                    my >= wins[i].y && my < wins[i].y + fh) { win_id = i; break; }
            }
        }

    /* ---- mouse wheel -------------------------------------------------
     * Scroll the list widget under the pointer (or the focused window's
     * focused list as a fallback), then hand the raw notches to the app so
     * it can scroll its own scroll-free surfaces (e.g. the text editor). */
    {
        int wheel = mouse_wheel();
        if (wheel && guest_mode && guest_host >= 0 && win_id == guest_host) {
            /* A hosted program owns the event queue while it runs, so the
             * host app cannot react: pan the guest surface here instead. */
            cde_guest_pan(0, -wheel * pref_wheel_lines * 2);
            screen_dirty = 1;
            wheel = 0;
        }
        if (wheel) {
            cde_widget_t *target = 0;
            cde_widget_t *under = 0;
            if (win_id >= 0 && part == PART_CLIENT) {
                cde_win_t *w = &wins[win_id];
                widget_at(win_id, mx - win_cx(w), my - win_cy(w), &under);
            }
            if (under && under->kind == CDE_W_LIST) target = under;
            if (!target) {
                for (int i = 0; i < widget_n; i++)
                    if (widgets[i].id == focus_widget &&
                        widgets[i].kind == CDE_W_LIST) { target = &widgets[i]; break; }
            }
            int rows = wheel * pref_wheel_lines;
            if (target) {
                list_scroll_to(target, target->scroll_top - rows);
                paint_widget(target);
            }
            cde_event_t e;
            e.type = CDE_EVT_WHEEL;
            e.widget = under ? under->id : -1;
            e.tag = win_id;
            e.x = mx; e.y = my; e.buttons = bt;
            e.key = rows; e.index = wheel;
            ev_push(&e);
        }
    }

    /* Right click: report what the pointer hit (window, widget, desktop
     * icon) and let the application decide which menu to open. */
    if (rclick) {
        cde_widget_t *wd = 0;
        if (win_id >= 0 && part == PART_CLIENT) {
            cde_win_t *w = &wins[win_id];
            widget_at(win_id, mx - win_cx(w), my - win_cy(w), &wd);
        } else if (win_id < 0 && part == PART_NONE) {
            widget_at(-1, mx, my, &wd);
        }
        cde_event_t e;
        e.type = CDE_EVT_RCLICK;
        e.widget = wd ? wd->id : -1;
        e.tag = win_id;
        e.x = mx; e.y = my; e.buttons = bt;
        e.key = -1;
        /* a right click on a list row reports which row it was, so a file
         * manager can select it and offer a per-item menu */
        if (wd && wd->kind == CDE_W_LIST && win_id >= 0) {
            int cy = my - win_cy(&wins[win_id]);
            int row = (cy - wd->y - 1) / LIST_ROW;
            if (row >= 0 && row < wd->list_n) e.key = row;
        }
        e.index = icon_at(mx, my);
        ev_push(&e);
    }

    /* ---- desktop shell: Start menu, taskbar, icons ---- */
    int menu_was_open = startm.open;
    int smi = startm.open ? start_item_at(mx, my) : -1;
    int on_start = startm.enabled && startbtn_at(mx, my);
    if (click) {
        if (startm.open && smi >= 0) start_activate(smi);
        else if (on_start) start_toggle(!startm.open);
        else if (startm.open) start_toggle(0);
    }
    if (startm.open && mouse_moved && smi >= 0 && smi != startm.hover) {
        startm.hover = smi;
        screen_dirty = 1;
    }

    /* pinned launcher click: same MENU/tag path as a Start-menu item so the
     * desktop launches the program through shell_cmd(). */
    int lb = launcher_at(mx, my);
    if (click && lb >= 0 && !on_start) {
        push_simple(CDE_EVT_MENU, -1, tblaunch.it[lb].tag, mx, my, bt, lb);
        screen_dirty = 1;
    }

    int tb = taskbtn_at(mx, my);
    if (click && tb >= 0 && !on_start && lb < 0) {
        if (wins[tb].focused && !wins[tb].minimized)
            cde_win_minimize(tb);
        else
            cde_win_focus(tb);
        push_simple(CDE_EVT_TASKBAR, tb, wins[tb].tag, mx, my, bt,
                    wins[tb].minimized);
    }

    /* single click selects an icon, a second click within 500 ms opens it */
    {
        static int      last_icon = -1;
        static uint32_t last_icon_t;
        int ic = icon_at(mx, my);
        if (click && part == PART_NONE && !menu_was_open && !on_start &&
            tb < 0 && my < GFX_H - TASKBAR_H) {
            if (ic >= 0) {
                for (int i = 0; i < CDE_MAX_ICONS; i++) icons[i].sel = 0;
                icons[ic].sel = 1;
                screen_dirty = 1;
                push_simple(CDE_EVT_CLICK, icons[ic].id, icons[ic].tag,
                            mx, my, bt, ic);
                uint32_t now = proc_ticks();
                if (ic == last_icon && (uint32_t)(now - last_icon_t) < 50) {
                    push_simple(CDE_EVT_ICON_OPEN, icons[ic].id, icons[ic].tag,
                                mx, my, bt, ic);
                    last_icon = -1;
                } else {
                    last_icon = ic;
                    last_icon_t = now;
                }
            } else {
                int any = 0;
                for (int i = 0; i < CDE_MAX_ICONS; i++) {
                    if (icons[i].sel) any = 1;
                    icons[i].sel = 0;
                }
                if (any) screen_dirty = 1;
            }
        }
    }

    /* an open drop-down gets the first click, even outside the frame */
    int open_win = -1;
    for (int i = 0; i < CDE_MAX_WINS; i++)
        if (wins[i].used && !wins[i].minimized && wins[i].open_menu >= 0)
            open_win = i;

    if (click) {
        int menu_handled = 0;

        /* an open drop-down consumes the click if it is inside the popup,
         * or toggles another title on the same menu bar */
        if (open_win >= 0) {
            cde_win_t *w = &wins[open_win];
            if (part == PART_DROPDOWN) {
                handle_menu_click(w, mx, my, bt);
                menu_handled = 1;
            } else if (part == PART_MENUBAR && menu_idx >= 0 &&
                       win_id == open_win) {
                cde_win_focus(open_win);
                if (w->open_menu == menu_idx) w->open_menu = -1;
                else { w->open_menu = menu_idx; w->hover_item = menu_first_item(w); }
                screen_dirty = 1;
                menu_handled = 1;
            } else {
                if (w->open_menu >= 0) screen_dirty = 1;
                w->open_menu = -1;
                w->hover_item = -1;
            }
        }

        if (win_id >= 0 && !menu_handled) {
            cde_win_t *w = &wins[win_id];
            if (part == PART_CLOSE) {
                /* The program window belongs to the desktop, not to the
                 * hosted program: closing it is the desktop's job.  The
                 * guest gets a QUIT from cde_poll_event() and exits. */
                if (guest_mode && win_id == guest_host)
                    cde_win_close(win_id);
                else
                    push_simple(CDE_EVT_WIN_CLOSE, win_id, w->tag, mx, my, bt, -1);
            } else if (part == PART_MIN) {
                cde_win_minimize(win_id);
            } else if (part == PART_MAX) {
                cde_win_focus(win_id);
                cde_win_maximize(win_id);
            } else if (part == PART_TITLE) {
                cde_win_focus(win_id);
                /* Win95: double-click the caption to toggle maximise/restore.
                 * Same 50-tick window as the file manager / editor double
                 * click, scoped to one window so fast clicks on two different
                 * captions do not count.  A longer window made a held/repeated
                 * click toggle maximise several times in one gesture. */
                uint32_t now = proc_ticks();
                int dbl = (win_id == last_title_win &&
                           (uint32_t)(now - last_title_t) < 50);
                if (dbl) {
                    cde_win_maximize(win_id);
                    /* Disarm both fields: leaving last_title_t set let a
                     * trailing click re-trigger maximise repeatedly. */
                    last_title_win = -1;
                    last_title_t = 0;
                } else {
                    last_title_win = win_id;
                    last_title_t = now;
                }
                /* A maximized window, or the second click of a double-click,
                 * must not start a move drag (Win95). */
                if (!dbl && !w->maximized) {
                    drag_mode = DRAG_MOVE;
                    drag_win = win_id;
                    drag_dx = mx - w->x;
                    drag_dy = my - w->y;
                }
            } else if (part == PART_GRIP) {
                cde_win_focus(win_id);
                /* A maximized window has no resize grip. */
                if (!w->maximized) {
                    drag_mode = DRAG_RESIZE;
                    drag_win = win_id;
                    drag_dx = mx;
                    drag_dy = my;
                    drag_cw = w->cw;
                    drag_ch = w->ch;
                }
            } else if (part == PART_MENUBAR && menu_idx >= 0) {
                cde_win_focus(win_id);
                w->open_menu = (w->open_menu == menu_idx) ? -1 : menu_idx;
                w->hover_item = menu_first_item(w);
                screen_dirty = 1;
            } else if (part == PART_CLIENT) {
                cde_win_focus(win_id);
                cde_widget_t *wd = 0;
                int cx = mx - win_cx(w), cy = my - win_cy(w);
                int id = widget_at(win_id, cx, cy, &wd);
                if (!id) focus_widget = 0;   /* empty client: keys go to the app */
                if (id) {
                    focus_widget = id;
                    if (wd->kind == CDE_W_EDIT) {
                        int pxo = (wd->style == CDE_STYLE_TERM && wd->label[0])
                                      ? gfx_text_width(wd->label) : 0;
                        wd->caret = (cx - wd->x - 3 - pxo + 3) / GFX_GLYPH_W;
                        if (wd->caret < 0) wd->caret = 0;
                        if (wd->caret > wd->text_len) wd->caret = wd->text_len;
                        paint_widget(wd);
                    } else if (wd->kind == CDE_W_LIST) {
                        int rows = list_rows(wd);
                        int right = wd->x + wd->w - 1;
                        if (list_has_scroll(wd) && cx >= right - 7) {
                            int by = wd->y + 1;
                            int bh = wd->h - 2;
                            if (cy < by + 8) {
                                list_scroll_to(wd, wd->scroll_top - 1);
                                paint_widget(wd);
                            } else if (cy >= by + bh - 8) {
                                list_scroll_to(wd, wd->scroll_top + 1);
                                paint_widget(wd);
                            } else {
                                scroll_drag = wd->id;
                                list_scroll_drag(wd, cy);
                            }
                        } else {
                            int row = (cy - wd->y - 1) / LIST_ROW;
                            if (row >= 0 && row < rows) {
                                list_select(wd, wd->scroll_top + row);
                                push_simple(CDE_EVT_LIST_SELECT, id, wd->tag,
                                            mx, my, bt, wd->list_sel);
                            }
                        }
                    } else if (wd->kind == CDE_W_CHECK || wd->kind == CDE_W_RADIO) {
                        wd->checked = wd->kind == CDE_W_RADIO ? 1 : !wd->checked;
                        paint_widget(wd);
                        push_simple(CDE_EVT_CLICK, id, wd->tag, mx, my, bt,
                                    wd->checked);
                    } else if (wd->kind == CDE_W_BUTTON) {
                        press_widget = id;
                        wd->pressed = 1;
                        paint_widget(wd);
                        push_simple(CDE_EVT_MOUSE_DOWN, id, wd->tag,
                                    mx, my, bt, -1);
                    }
                }
            }
        } else {
            /* desktop widgets (legacy) */
            cde_widget_t *wd = 0;
            int id = widget_at(-1, mx, my, &wd);
            if (id) {
                focus_widget = id;
                if (wd->kind == CDE_W_BUTTON) {
                    press_widget = id;
                    wd->pressed = 1;
                    paint_widget(wd);
                    push_simple(CDE_EVT_MOUSE_DOWN, id, wd->tag, mx, my, bt, -1);
                } else if (wd->kind == CDE_W_CHECK) {
                    wd->checked = !wd->checked;
                    paint_widget(wd);
                    push_simple(CDE_EVT_CLICK, id, wd->tag, mx, my, bt, wd->checked);
                } else if (wd->kind == CDE_W_LIST) {
                    int row = (my - wd->y - 1) / LIST_ROW;
                    if (row >= 0) {
                        list_select(wd, wd->scroll_top + row);
                        push_simple(CDE_EVT_LIST_SELECT, id, wd->tag,
                                    mx, my, bt, wd->list_sel);
                    }
                }
            }
        }
    }

    /* drag move / resize */
    if (drag_win >= 0 && wins[drag_win].used) {
        cde_win_t *w = &wins[drag_win];
        if (bt & CDE_BTN_LEFT) {
            if (drag_mode == DRAG_MOVE) {
                w->x = mx - drag_dx;
                w->y = my - drag_dy;
                win_clamp(w);
                screen_dirty = 1;
            } else if (drag_mode == DRAG_RESIZE) {
                int nw = drag_cw + (mx - drag_dx);
                int nh = drag_ch + (my - drag_dy);
                if (nw != w->cw || nh != w->ch) {
                    if (win_realloc(w, nw, nh)) { /* buffer repainted */ }
                }
            }
        } else {
            int moved = drag_win;
            int mode = drag_mode;
            drag_mode = DRAG_NONE;
            drag_win = -1;
            if (mode == DRAG_MOVE)
                push_simple(CDE_EVT_WIN_MOVED, moved, w->tag, mx, my, bt, -1);
            else {
                push_resize(moved, w->tag, w->cw, w->ch, mx, my, bt);
            }
        }
    }

    /* scroll-bar thumb drag */
    if (scroll_drag >= 0) {
        cde_widget_t *wd = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == scroll_drag) wd = &widgets[i];
        if (!wd || !wd->kind || !(bt & CDE_BTN_LEFT)) {
            scroll_drag = -1;
        } else if (win_id == wd->win && win_id >= 0) {
            cde_win_t *w = &wins[win_id];
            list_scroll_drag(wd, my - win_cy(w));
        }
    }

    /* release over a pressed button = click */
    if (release && press_widget >= 0) {
        cde_widget_t *wd = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == press_widget) wd = &widgets[i];
        if (wd && wd->kind) {
            wd->pressed = 0;
            paint_widget(wd);
            int cx, cy;
            if (wd->win >= 0) {
                cde_win_t *w = win_by_id(wd->win);
                if (!w) { press_widget = -1; goto after_release; }
                cx = mx - win_cx(w); cy = my - win_cy(w);
            } else { cx = mx; cy = my; }
            if (cx >= wd->x && cx < wd->x + wd->w &&
                cy >= wd->y && cy < wd->y + wd->h) {
                push_simple(CDE_EVT_MOUSE_UP, wd->id, wd->tag, mx, my, bt, -1);
                push_simple(CDE_EVT_CLICK, wd->id, wd->tag, mx, my, bt, -1);
            }
        }
        press_widget = -1;
    }
after_release:

    /* hover: caption buttons and menu items */
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        cde_win_t *w = &wins[i];
        int hc = 0, hm = 0, hn = 0, hg = 0;
        if (w->used && !w->minimized && i == win_id) {
            hc = (part == PART_CLOSE);
            hm = (part == PART_MAX);
            hn = (part == PART_MIN);
            hg = (part == PART_GRIP);
        }
        if (w->hover_close != hc || w->hover_max != hm ||
            w->hover_min != hn || w->hover_grip != hg) screen_dirty = 1;
        w->hover_close = hc; w->hover_max = hm;
        w->hover_min = hn; w->hover_grip = hg;

        if (w->used && !w->minimized && w->open_menu >= 0 &&
            i == open_win && part == PART_DROPDOWN) {
            int n = w->mi_n[w->open_menu];
            int dx, dy, dw, dh;
            dropdown_rect(w, &dx, &dy, &dw, &dh);
            int y = dy + 2;
            int found = -1;
            for (int k = 0; k < n; k++) {
                int fl = w->mi[w->open_menu][k].flags;
                int h = (fl & CDE_MENU_SEP) ? MENU_SEP_H : MENU_ITEM_H;
                if (!(fl & CDE_MENU_SEP) && my >= y && my < y + h)
                    found = k;
                y += h;
            }
            if (w->hover_item != found) screen_dirty = 1;
            w->hover_item = found;
        } else if (w->open_menu >= 0 && part != PART_DROPDOWN && mouse_moved) {
            if (w->hover_item != -1) screen_dirty = 1;
            w->hover_item = -1;
        }
    }

    /* hover for controls under the pointer */
    {
        int hov = 0;
        cde_widget_t *wd = 0;
        if (win_id >= 0) {
            cde_win_t *w = &wins[win_id];
            if (part == PART_CLIENT)
                hov = widget_at(win_id, mx - win_cx(w), my - win_cy(w), &wd);
        } else if (part == PART_NONE) {
            hov = widget_at(-1, mx, my, &wd);
        }
        if (hov != g_hover_widget) {
            int old = g_hover_widget;
            g_hover_widget = hov;
            for (int i = 0; i < widget_n; i++)
                if (widgets[i].id == old || widgets[i].id == hov) {
                    widgets[i].hover = (widgets[i].id == hov);
                    paint_widget(&widgets[i]);
                }
        }
    }

    /* ---- keyboard ---- */
    int k = kb_peekkey();

    /* the context menu owns the keyboard while it is open */
    if (popm.open && k) {
        if (k == KB_UP || k == KB_DOWN) {
            int idx = popm.hover;
            if (idx < 0) idx = (k == KB_DOWN) ? -1 : popm.n;
            for (int step = 0; step < popm.n; step++) {
                idx += (k == KB_DOWN) ? 1 : -1;
                if (idx < 0) idx = popm.n - 1;
                if (idx >= popm.n) idx = 0;
                if (!(popm.it[idx].flags & (CDE_MENU_SEP | CDE_MENU_DISABLED)))
                    break;
            }
            if (idx != popm.hover) { popm.hover = idx; screen_dirty = 1; }
            k = 0;
        } else if (k == '\n') {
            int idx = popm.hover;
            if (idx >= 0 && idx < popm.n &&
                !(popm.it[idx].flags & (CDE_MENU_SEP | CDE_MENU_DISABLED))) {
                push_simple(CDE_EVT_MENU, -1, popm.it[idx].tag, mx, my, bt, idx);
                popup_dismiss(1);
            } else {
                popup_dismiss(0);
            }
            k = 0;
        } else if (k == 27) {
            popup_dismiss(0);
            k = 0;
        } else {
            /* letters inside an open menu never reach the control behind */
            int lc = (k >= 'A' && k <= 'Z') ? k + 32 : k;
            for (int i = 0; i < popm.n; i++) {
                int fl = popm.it[i].flags;
                if (fl & (CDE_MENU_SEP | CDE_MENU_DISABLED)) continue;
                if (menu_accel(popm.it[i].label) != lc) continue;
                push_simple(CDE_EVT_MENU, -1, popm.it[i].tag, mx, my, bt, i);
                popup_dismiss(1);
                break;
            }
            k = 0;
        }
    }

    /* the Start menu owns the keyboard while it is open */
    if (startm.open && k) {
        if (k == KB_UP || k == KB_DOWN) {
            int idx = startm.hover;
            int n = start_total();
            if (n > 0) {
                if (idx < 0) idx = (k == KB_DOWN) ? -1 : n;
                for (int step = 0; step < n; step++) {
                    idx += (k == KB_DOWN) ? 1 : -1;
                    if (idx < 0) idx = n - 1;
                    if (idx >= n) idx = 0;
                    if (start_vir_enabled(idx)) break;
                }
                if (idx != startm.hover) { startm.hover = idx; screen_dirty = 1; }
            }
        } else if (k == '\n') {
            if (startm.hover >= 0) start_activate(startm.hover);
        } else if (k == 27) {
            start_toggle(0);
        }
        k = 0;                       /* never leak keys behind the popup */
    }

    /* Alt+letter opens the matching menu, the way Windows does.  Menu bar
     * titles are plain words, so their first letter is the accelerator. */
    if (k && kb_alt()) {
        if (k >= 'A' && k <= 'Z') k += 32;
        if (k >= 'a' && k <= 'z') {
            int fw = focused_win();
            if (fw >= 0) {
                cde_win_t *w = &wins[fw];
                for (int i = 0; i < w->menu_n; i++) {
                    char c = w->menu_t[i][0];
                    if (c >= 'A' && c <= 'Z') c += 32;
                    if (c == k) {
                        w->open_menu = i;
                        w->hover_item = menu_first_item(w);
                        screen_dirty = 1;
                        k = 0;
                        break;
                    }
                }
            }
        }
    }

    /* keyboard navigation in an open drop-down */
    {
        int om = -1;
        for (int i = 0; i < CDE_MAX_WINS; i++)
            if (wins[i].used && wins[i].open_menu >= 0) om = i;
        if (om >= 0 && k) {
            cde_win_t *w = &wins[om];
            int n = w->mi_n[w->open_menu];
            if (k == KB_DOWN || k == KB_UP) {
                int start = w->hover_item;
                if (start < 0) start = (k == KB_DOWN) ? -1 : n;
                int idx = start;
                for (int step = 0; step < n; step++) {
                    idx += (k == KB_DOWN) ? 1 : -1;
                    if (idx < 0) idx = n - 1;
                    if (idx >= n) idx = 0;
                    if (!(w->mi[w->open_menu][idx].flags & (CDE_MENU_SEP | CDE_MENU_DISABLED)))
                        break;
                }
                if (idx != w->hover_item) { w->hover_item = idx; screen_dirty = 1; }
                k = 0;
            } else if (k == KB_LEFT || k == KB_RIGHT) {
                int m = w->open_menu + (k == KB_RIGHT ? 1 : -1);
                if (m < 0) m = w->menu_n - 1;
                if (m >= w->menu_n) m = 0;
                w->open_menu = m; w->hover_item = menu_first_item(w);
                screen_dirty = 1; k = 0;
            } else if (k == '\n') {
                int idx = w->hover_item;
                if (idx >= 0 && idx < n &&
                    !(w->mi[w->open_menu][idx].flags &
                      (CDE_MENU_SEP | CDE_MENU_DISABLED))) {
                    push_simple(CDE_EVT_MENU, (int)(w - wins),
                                w->mi[w->open_menu][idx].tag, mx, my, bt, idx);
                    w->open_menu = -1; w->hover_item = -1; screen_dirty = 1;
                    k = 0;
                }
            } else if (k != 27) {
                /* accelerator letter; unmatched keys stay inside the menu so
                 * they never leak into the focused control behind it */
                int lc = (k >= 'A' && k <= 'Z') ? k + 32 : k;
                for (int i = 0; i < n; i++) {
                    int fl = w->mi[w->open_menu][i].flags;
                    if (fl & (CDE_MENU_SEP | CDE_MENU_DISABLED)) continue;
                    if (menu_accel(w->mi[w->open_menu][i].label) != lc) continue;
                    push_simple(CDE_EVT_MENU, (int)(w - wins),
                                w->mi[w->open_menu][i].tag, mx, my, bt, i);
                    w->open_menu = -1; w->hover_item = -1; screen_dirty = 1;
                    break;
                }
                k = 0;
            }
        }
    }

    if (k == 27) {
        int handled = 0;
        for (int i = 0; i < CDE_MAX_WINS; i++)
            if (wins[i].used && wins[i].open_menu >= 0) {
                wins[i].open_menu = -1; handled = 1;
            }
        if (!handled)
            push_simple(CDE_EVT_QUIT, -1, 0, mx, my, bt, -1);
    } else if (k == '\t') {
        focus_cycle();
    } else if (k) {
        cde_widget_t *f = 0;
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].id == focus_widget) f = &widgets[i];
        /* a control only sees keys while its own window has the focus, so a
         * terminal edit box cannot swallow typing meant for the editor */
        if (f && f->win >= 0 && f->win != focused_win()) f = 0;
        int consumed = 0;
        if (f && f->kind == CDE_W_EDIT) {
            if (k == '\n') {
                push_simple(CDE_EVT_EDIT_SUBMIT, f->id, f->tag, mx, my, bt,
                            f->text_len);
                consumed = 1;
            } else if (k == KB_UP || k == KB_DOWN ||
                       k == 0x01 || k == 0x15) {
                /* Do not swallow history / line-edit keys: the GUI terminal
                 * uses Up/Down for history and ^A / ^U to clear the input
                 * line (cmd-style).  consumed stays 0, so the key is pushed
                 * as CDE_EVT_KEY for the application to handle. */
            } else {
                edit_key(f, k, mx, my, bt);
                consumed = 1;
            }
        } else if (f && f->kind == CDE_W_LIST) {
            if (k == KB_UP || k == KB_DOWN) {
                list_select(f, f->list_sel + (k == KB_UP ? -1 : 1));
                push_simple(CDE_EVT_LIST_SELECT, f->id, f->tag, mx, my, bt,
                            f->list_sel);
                consumed = 1;
            } else if (k == '\n') {
                push_simple(CDE_EVT_CLICK, f->id, f->tag, mx, my, bt, f->list_sel);
                consumed = 1;
            }
        } else if (f && (f->kind == CDE_W_BUTTON || f->kind == CDE_W_CHECK ||
                         f->kind == CDE_W_RADIO)) {
            if (k == '\n' || k == ' ') {
                if (f->kind != CDE_W_BUTTON) {
                    if (f->kind == CDE_W_CHECK) f->checked = !f->checked;
                    else f->checked = 1;
                    paint_widget(f);
                }
                push_simple(CDE_EVT_CLICK, f->id, f->tag, mx, my, bt,
                            f->kind == CDE_W_BUTTON ? -1 : f->checked);
                consumed = 1;
            }
        }
        if (!consumed) {
            cde_event_t e;
            e.type = CDE_EVT_KEY; e.widget = -1; e.tag = 0;
            e.x = mx; e.y = my; e.buttons = bt; e.key = k; e.index = -1;
            ev_push(&e);
        }
    }

    if (mouse_dx() != 0 || mouse_dy() != 0) {
        cde_event_t e;
        e.type = CDE_EVT_MOUSE_MOVE;
        e.widget = g_hover_widget ? g_hover_widget : -1;
        e.tag = 0; e.x = mx; e.y = my; e.buttons = bt;
        e.key = 0; e.index = -1;
        ev_push(&e);
    }

    prev_buttons = bt;

    /* Repaint.  The shell (wallpaper icons, Start menu) lives on the
     * desktop and needs a full composite even when no window is open --
     * the old legacy path only repainted the taskbar on pointer motion,
     * which left the Start popup invisible until a window existed. */
    /* A hosted program usually draws with the bare gfx primitives and never
     * asks for a redraw, so its surface has to be copied into the host
     * window on every poll or the window would stay blank. */
    if (guest_mode) screen_dirty = 1;
    if (screen_dirty || drag_mode != DRAG_NONE) {
        compose();
    } else if (win_used() > 0) {
        cursor_hide();          /* no full repaint: restore old cursor */
    } else if (mouse_dx() != 0 || mouse_dy() != 0) {
        cursor_hide();
        paint_taskbar();
        for (int i = 0; i < widget_n; i++)
            if (widgets[i].win < 0) paint_widget(&widgets[i]);
    }

    cursor_show();
    gfx_flush();
    guest_tgt_base();
    return ev_pop(ev);
}

/* ---- user preferences (API 2.11) ------------------------------------ */

void cde_set_wheel_lines(int n) {
    if (n < 1) n = 1;
    if (n > 8) n = 8;
    pref_wheel_lines = n;
}
int cde_get_wheel_lines(void) { return pref_wheel_lines; }

void cde_set_taskbar_fold(int mode) {
    if (mode < CDE_FOLD_FULL || mode > CDE_FOLD_NUMBER) return;
    pref_taskbar_fold = mode;
    screen_dirty = 1;
}
int cde_get_taskbar_fold(void) { return pref_taskbar_fold; }

int cde_set_resolution(int scale) {
    if (!cde_active) return -1;
    /* The desktop is fixed at the native 2x 640x480x32 mode.  The old
     * runtime switch to 320x200 shrank the framebuffer to 1x, which made
     * the 8x12 UI font tiny and unreadable, and flipping back could fail
     * on some SVGA revisions (reported as "640x400 needs SVGA").  Accept
     * only the scale the desktop is already running at; never change it. */
    return (scale == gfx_scale()) ? 0 : -1;
}
int cde_get_resolution(void) { return gfx_scale(); }

int cde_mouse_wheel(void) { return mouse_wheel(); }

int cde_win_by_index(int index) {
    int n = 0;
    for (int i = 0; i < CDE_MAX_WINS; i++) {
        if (!wins[i].used) continue;
        if (n == index) return i;
        n++;
    }
    return -1;
}
int cde_wins_open_count(void) { return win_used(); }

const char *cde_time_text(void) {
    static char buf[6];
    rtc_time_t t;
    rtc_read(&t);
    buf[0] = (char)('0' + (t.hour / 10) % 10);
    buf[1] = (char)('0' + t.hour % 10);
    buf[2] = ':';
    buf[3] = (char)('0' + (t.minute / 10) % 10);
    buf[4] = (char)('0' + t.minute % 10);
    buf[5] = 0;
    return buf;
}
