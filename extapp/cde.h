#ifndef CDE_CLIENT_H_GUARD
#define CDE_CLIENT_H_GUARD

#include "ce_abi.h"

/*
 * cde.h - CatOS Desktop Environment (CDE) client header for CE GUI programs.
 *
 * This is the header a CE GUI app includes instead of poking the hardware
 * itself.  The kernel CDE core owns the desktop, windows, widgets, the mouse
 * cursor and the event queue; this header only forwards calls through the CE
 * API table and mirrors the shared event ABI defined in the kernel
 * include/cde.h (the two definitions must stay in sync).
 *
 * Minimal skeleton:
 *
 *     #include "cde.h"
 *
 *     catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;
 *
 *     __attribute__((section(".text.ce_entry")))
 *     int ce_main(int argc, char **argv) {
 *         (void)argc; (void)argv;
 *         cde_enter("My Desktop App");
 *         int quit = cde_button(20, 150, 120, 28, "Quit", 1);
 *         cde_event_t ev;
 *         for (;;) {
 *             if (!cde_poll_event(&ev)) continue;  (idle: keep pumping)
 *             if (ev.type == CDE_EVT_QUIT) break;
 *             if (ev.type == CDE_EVT_CLICK && ev.widget == quit) break;
 *         }
 *         cde_exit();
 *         return 0;
 *     }
 *
 * Drawing coordinates are screen pixels: 320 x 200 (VGA mode 13h).
 */

/* ---- dimensions ---- */
#define CDE_W 320
#define CDE_H 200

/* ---- palette indices 0..15 (VGA/EGA colors) ---- */
enum {
    CDE_BLACK = 0,    CDE_BLUE = 1,    CDE_GREEN = 2,    CDE_CYAN = 3,
    CDE_RED = 4,      CDE_MAGENTA = 5, CDE_BROWN = 6,    CDE_GREY = 7,
    CDE_DARKGREY = 8, CDE_LBLUE = 9,   CDE_LGREEN = 10,  CDE_LCYAN = 11,
    CDE_LRED = 12,    CDE_LMAGENTA = 13, CDE_YELLOW = 14, CDE_WHITE = 15
};

/* ---- event types ---- */
#define CDE_EVT_NONE        0
#define CDE_EVT_MOUSE_MOVE  1
#define CDE_EVT_MOUSE_DOWN  2
#define CDE_EVT_MOUSE_UP    3
#define CDE_EVT_CLICK       4
#define CDE_EVT_KEY         5
#define CDE_EVT_LIST_SELECT 6
#define CDE_EVT_QUIT        7
#define CDE_EVT_WIN_CLOSE   8   /* window ev.widget's [x] button pressed */
#define CDE_EVT_WIN_MOVED   9   /* window ev.widget finished being dragged */
#define CDE_EVT_MENU        10  /* menu item chosen; ev.tag = item tag */
#define CDE_EVT_WIN_RESIZED 11  /* client size changed; index = cw, key = ch */
#define CDE_EVT_EDIT_CHANGED 12 /* edit box text changed */
#define CDE_EVT_EDIT_SUBMIT  13 /* Enter pressed in an edit box */
#define CDE_EVT_WIN_MINIMIZED 14/* window ev.widget was minimised */
#define CDE_EVT_ICON_OPEN   15  /* desktop icon double-clicked */
#define CDE_EVT_TASKBAR     16  /* taskbar window button clicked */
#define CDE_EVT_START       17  /* Start button clicked; ev.index = open state */
#define CDE_EVT_WHEEL       18  /* wheel notches in ev.index (positive = up);
                                 * ev.widget = widget under cursor, ev.tag = window */
#define CDE_EVT_RCLICK      19  /* right button pressed; ev.widget = widget under
                                 * the cursor, ev.tag = window id (-1 desktop),
                                 * ev.index = desktop icon index (-1 none) */
#define CDE_EVT_POPUP_CLOSE 20  /* a context menu closed; ev.index = 1 when an
                                 * item was chosen, 0 when it was dismissed */

/* ---- CDE fold preferences ---- */
#define CDE_FOLD_FULL       0
#define CDE_FOLD_SHORT      1
#define CDE_FOLD_NUMBER     2

/* ---- widget kinds ---- */
#define CDE_W_BUTTON 1
#define CDE_W_LIST   2
#define CDE_W_LABEL  3   /* static text, never receives mouse events */
#define CDE_W_CHECK  4   /* checkbox; CLICK event's index = new state (0/1) */
#define CDE_W_RADIO  5   /* radio button */
#define CDE_W_EDIT   6   /* single-line text field */
#define CDE_W_PROGRESS 7 /* progress bar */
#define CDE_W_GROUP  8   /* group box */

/* menu item flags */
#define CDE_MENU_SEP       0x01
#define CDE_MENU_DISABLED  0x02
#define CDE_MENU_CHECKED   0x04

/* ---- mouse button mask ---- */
#define CDE_BTN_LEFT    0x01
#define CDE_BTN_RIGHT   0x02
#define CDE_BTN_MIDDLE  0x04

/* ---- shared event structure (must match kernel include/cde.h) ---- */
typedef struct {
    int type;          /* CDE_EVT_* */
    int widget;        /* widget id, -1 when none */
    int tag;           /* app tag supplied at widget creation */
    int x, y;          /* mouse position (screen coords) */
    int buttons;       /* held button mask */
    int key;           /* ASCII / special code for CDE_EVT_KEY */
    int index;         /* selected row for CDE_EVT_LIST_SELECT */
} cde_event_t;

/* ===================================================================== */
/* desktop lifecycle + widgets                                           */
/* ===================================================================== */

/* switch into mode 13h, initialize the CDE desktop; returns 0 on success */
/* ---- windows (API 2.6) ---- */
#define CDE_MAX_WINS      6
#define CDE_MAX_WIDGETS   40
#define CDE_LIST_MAX      24
#define CDE_LABEL_MAX     40
#define CDE_TEXT_MAX      48

static inline int  cde_win_create(int x, int y, int cw, int ch, const char *t, int tag)
                                                     { return CE_API()->cde_win_create(x,y,cw,ch,t,tag); }
static inline void cde_win_close(int id)             { CE_API()->cde_win_close(id); }
static inline void cde_win_move(int id, int x, int y){ CE_API()->cde_win_move(id,x,y); }
static inline void cde_win_focus(int id)             { CE_API()->cde_win_focus(id); }
static inline int  cde_win_begin(int id)             { return CE_API()->cde_win_begin(id); }
static inline void cde_win_end(void)                 { CE_API()->cde_win_end(); }

static inline int  cde_enter(const char *title)      { return CE_API()->cde_enter(title); }
/* leave the desktop and restore the text console for the shell */
static inline void cde_exit(void)                    { CE_API()->cde_exit(); }
/* create a push button; returns a widget id or -1 on failure */
static inline int  cde_button(int x, int y, int w, int h, const char *label, int tag) {
    return CE_API()->cde_button(x, y, w, h, label, tag);
}
/* create a list box; returns a widget id or -1 on failure */
static inline int  cde_list(int x, int y, int w, int h, int tag) {
    return CE_API()->cde_list(x, y, w, h, tag);
}
/* fill a previously created list box with n NUL-terminated strings */
static inline void cde_list_items(int id, const char **items, int n) {
    CE_API()->cde_list_items(id, items, n);
}
/* static text label (not clickable); color is a CDE_* palette index */
static inline int  cde_label(int x, int y, const char *text, int color) {
    return CE_API()->cde_label(x, y, text, color);
}
/* checkbox; the CLICK event carries the new state in ev.index (0/1) */
static inline int  cde_checkbox(int x, int y, int w, int h,
                                const char *label, int checked, int tag) {
    return CE_API()->cde_checkbox(x, y, w, h, label, checked, tag);
}
static inline int  cde_checked(int id)                { return CE_API()->cde_checked(id); }
/* progress bar, 0..100; call it whenever the value changes */
static inline void cde_progress(int x, int y, int w, int h, int pct) {
    CE_API()->cde_progress(x, y, w, h, pct);
}
/* pump the CDE event queue; fills ev, returns 1 when an event was available */
static inline int  cde_poll_event(cde_event_t *ev)   { return CE_API()->cde_poll_event(ev); }
/* force a full repaint of the desktop, widgets and cursor */
static inline void cde_redraw(void)                   { CE_API()->cde_redraw(); }

/* ---- window controls (API 2.7, client-relative coordinates) ---- */
static inline int cde_win_menubar(int w, const char *t) { return CE_API()->cde_win_menubar(w, t); }
static inline int cde_win_menu_item(int w, int m, const char *l, int tag, int fl) {
    return CE_API()->cde_win_menu_item(w, m, l, tag, fl);
}
static inline void cde_win_status(int w, const char *t) { CE_API()->cde_win_status(w, t); }
static inline int cde_win_button(int w, int x, int y, int cw, int ch, const char *l, int tag) {
    return CE_API()->cde_win_button(w, x, y, cw, ch, l, tag);
}
static inline int cde_win_label(int w, int x, int y, const char *t, int c) {
    return CE_API()->cde_win_label(w, x, y, t, c);
}
static inline int cde_win_check(int w, int x, int y, int cw, int ch,
                                const char *l, int on, int tag) {
    return CE_API()->cde_win_check(w, x, y, cw, ch, l, on, tag);
}
static inline int cde_win_radio(int w, int x, int y, int cw, int ch,
                                const char *l, int on, int tag) {
    return CE_API()->cde_win_radio(w, x, y, cw, ch, l, on, tag);
}
static inline int cde_win_edit(int w, int x, int y, int cw, int ch,
                               const char *t, int max, int tag) {
    return CE_API()->cde_win_edit(w, x, y, cw, ch, t, max, tag);
}
static inline int cde_win_list(int w, int x, int y, int cw, int ch, int tag) {
    return CE_API()->cde_win_list(w, x, y, cw, ch, tag);
}
static inline int cde_win_progress(int w, int x, int y, int cw, int ch, int pct) {
    return CE_API()->cde_win_progress(w, x, y, cw, ch, pct);
}
static inline void cde_win_group(int w, int x, int y, int cw, int ch, const char *l) {
    CE_API()->cde_win_group(w, x, y, cw, ch, l);
}
static inline void cde_win_progress_value(int id, int pct) {
    CE_API()->cde_win_progress_value(id, pct);
}
static inline int cde_get_text(int id, char *b, int max) { return CE_API()->cde_get_text(id, b, max); }
static inline void cde_set_text(int id, const char *t) { CE_API()->cde_set_text(id, t); }
static inline int cde_focused_widget(void) { return CE_API()->cde_focused_widget(); }
static inline int cde_win_resize(int id, int cw, int ch) { return CE_API()->cde_win_resize(id, cw, ch); }
static inline int cde_win_maximize(int id) { return CE_API()->cde_win_maximize(id); }
static inline int cde_win_minimize(int id) { return CE_API()->cde_win_minimize(id); }
static inline int cde_win_is_maximized(int id) { return CE_API()->cde_win_is_maximized(id); }
static inline int cde_win_is_minimized(int id) { return CE_API()->cde_win_is_minimized(id); }

/* ---- widget looks (API 2.14) ----
 * CDE_STYLE_TERM paints a list like the text console: black paper, white
 * output and green "catos:/dir$ cmd" rows.  The same style on an edit box
 * gives it a black field plus a green prompt prefix. */
#define CDE_STYLE_NORMAL 0
#define CDE_STYLE_TERM   1

static inline void cde_widget_style(int id, int style) {
    CE_API()->cde_widget_style(id, style);
}
static inline void cde_set_prompt(int id, const char *t) {
    CE_API()->cde_set_prompt(id, t);
}
static inline void cde_poweroff(void) { CE_API()->poweroff(); }

/* ---- desktop shell (API 2.8) ---- */
#define CDE_ICON_COMPUTER 1
#define CDE_ICON_FOLDER   2
#define CDE_ICON_TERMINAL 3
#define CDE_ICON_EDITOR   4
#define CDE_ICON_APP      5

static inline void cde_desktop_color(int c) { CE_API()->cde_desktop_color(c); }
static inline int  cde_desk_icon(int x, int y, int kind,
                                 const char *label, int tag) {
    return CE_API()->cde_desk_icon(x, y, kind, label, tag);
}
static inline int  cde_start_button(const char *label) {
    return CE_API()->cde_start_button(label);
}
static inline void cde_start_clear(void) { CE_API()->cde_start_clear(); }
static inline int  cde_start_item(const char *l, int tag, int fl) {
    return CE_API()->cde_start_item(l, tag, fl);
}
static inline int  cde_focused_win(void) { return CE_API()->cde_focused_win(); }
static inline void cde_list_select(int id, int idx) { CE_API()->cde_list_select(id, idx); }
static inline void cde_focus_widget(int id) { CE_API()->cde_focus_widget(id); }
static inline void cde_list_scroll(int id, int top) { CE_API()->cde_list_scroll(id, top); }

/* ===================================================================== */
/* raw graphics primitives (mode 13h framebuffer)                        */
/* ===================================================================== */

static inline void gfx_clear(int color)                       { CE_API()->gfx_clear(color); }
static inline void gfx_pixel(int x, int y, int color)         { CE_API()->gfx_pixel(x, y, color); }
static inline void gfx_line(int x0, int y0, int x1, int y1, int color) {
    CE_API()->gfx_line(x0, y0, x1, y1, color);
}
static inline void gfx_rect(int x, int y, int w, int h, int color) {
    CE_API()->gfx_rect(x, y, w, h, color);
}
static inline void gfx_fill_rect(int x, int y, int w, int h, int color) {
    CE_API()->gfx_fill_rect(x, y, w, h, color);
}
static inline void gfx_circle(int cx, int cy, int r, int color) {
    CE_API()->gfx_circle(cx, cy, r, color);
}
static inline void gfx_fill_circle(int cx, int cy, int r, int color) {
    CE_API()->gfx_fill_circle(cx, cy, r, color);
}
static inline void gfx_text(int x, int y, int color, const char *s) {
    CE_API()->gfx_text(x, y, color, s);
}
static inline void gfx_hline(int x, int y, int w, int color) {
    CE_API()->gfx_hline(x, y, w, color);
}
static inline void gfx_vline(int x, int y, int h, int color) {
    CE_API()->gfx_vline(x, y, h, color);
}
static inline int  gfx_text_width(const char *s) { return CE_API()->gfx_text_width(s); }
static inline int  gfx_text_height(void)         { return CE_API()->gfx_text_height(); }

/* ===================================================================== */
/* raw mouse state                                                       */
/* ===================================================================== */

static inline int mouse_x(void)        { return CE_API()->mouse_x(); }
static inline int mouse_y(void)        { return CE_API()->mouse_y(); }
static inline int mouse_buttons(void)  { return CE_API()->mouse_buttons(); }
static inline int mouse_dx(void)       { return CE_API()->mouse_dx(); }
static inline int mouse_dy(void)       { return CE_API()->mouse_dy(); }
/* 1 exactly once per left-button press (edge, consumed on read) */
static inline int mouse_left_clicked(void) { return CE_API()->mouse_left_clicked(); }

/* ===================================================================== */
/* API 2.11: wheel + user preferences                                     */
/* ===================================================================== */
static inline int  mouse_wheel(void)         { return CE_API()->mouse_wheel(); }
static inline void mouse_speed(int num, int den) { CE_API()->mouse_set_speed(num, den); }
static inline void wheel_lines(int n)        { CE_API()->cde_set_wheel_lines(n); }
static inline int  wheel_lines_get(void)     { return CE_API()->cde_get_wheel_lines(); }
static inline void taskbar_fold(int mode)    { CE_API()->cde_set_taskbar_fold(mode); }
static inline int  taskbar_fold_get(void)    { return CE_API()->cde_get_taskbar_fold(); }
static inline void desk_color(int c)         { CE_API()->cde_set_desktop_color(c); }
static inline int  desk_color_get(void)      { return CE_API()->cde_get_desktop_color(); }
static inline int  set_resolution(int s)     { return CE_API()->cde_set_resolution(s); }
static inline int  resolution_get(void)      { return CE_API()->cde_get_resolution(); }
static inline int  win_by_index(int i)       { return CE_API()->cde_win_by_index(i); }
static inline int  wins_open_count(void)     { return CE_API()->cde_wins_open_count(); }
static inline void set_checked(int id, int v){ CE_API()->cde_set_checked(id, v); }

/* ===================================================================== */
/* API 2.12: rename, program kind, context menus, guest windows           */
/* ===================================================================== */

/* rename a file or a directory (same volume, no overwrite) */
static inline int fs_rename(const char *src, const char *dst) {
    return CE_API()->fs_rename(src, dst);
}
/* 1 = GUI program (drives CDE), 0 = console program, -1 = not a .ce */
static inline int fs_ce_kind(const char *path) {
    return CE_API()->fs_ce_kind(path);
}

/* context menu: start collecting items, then show it.  The core hit-tests
 * the popup and reports the chosen item as CDE_EVT_MENU with its tag,
 * followed by CDE_EVT_POPUP_CLOSE. */
static inline int  popup_start(int x, int y)            { return CE_API()->cde_popup_start(x, y); }
static inline int  popup_item(const char *l, int t, int f) { return CE_API()->cde_popup_item(l, t, f); }
static inline void popup_show(void)                     { CE_API()->cde_popup_show(); }
static inline void popup_close(void)                    { CE_API()->cde_popup_close(); }

/* host a GUI program's 320x200 screen inside a window */
static inline int  guest_begin(int cw, int ch, const char *title) {
    return CE_API()->cde_guest_begin(cw, ch, title);
}
static inline void guest_end(void)      { CE_API()->cde_guest_end(); }
static inline int  guest_active(void)   { return CE_API()->cde_guest_active(); }
static inline void guest_pan(int dx, int dy) { CE_API()->cde_guest_pan(dx, dy); }
static inline void win_title(int id, const char *t) { CE_API()->cde_win_title(id, t); }

/* ---- background jobs (API 2.13) ------------------------------------
 * A window cannot wait for a program: start it, then pump the id from the
 * event loop.  `cde_job_read` never blocks; `cde_job_state` tells you when
 * to show the exit code and call `cde_job_close`. */
static inline int  job_start(const char *cwd, const char *path, const char *args)
{ return CE_API()->cde_job_start(cwd, path, args); }
static inline int  job_shell(const char *cwd, const char *cmdline)
{ return CE_API()->cde_job_shell(cwd, cmdline); }
static inline int  job_read(int job, char *buf, int cap)
{ return CE_API()->cde_job_read(job, buf, cap); }
static inline int  job_write(int job, const char *buf, int n)
{ return CE_API()->cde_job_write(job, buf, n); }
static inline int  job_state(int job) { return CE_API()->cde_job_state(job); }
static inline int  job_exit(int job)  { return CE_API()->cde_job_exit(job); }
static inline void job_close(int job) { CE_API()->cde_job_close(job); }

#endif
