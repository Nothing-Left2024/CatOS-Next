#ifndef CDE_KERNEL_H_GUARD
#define CDE_KERNEL_H_GUARD

#include <stdint.h>

/*
 * CDE - CatOS Desktop Environment, shared ABI between the kernel CDE core and
 * CE GUI programs.
 *
 * Architecture: a GUI CE program never touches the VGA framebuffer or the
 * mouse controller directly.  It calls the CDE core through the extended CE
 * API table: the core owns the desktop, windows, widgets, the mouse cursor
 * and the event queue.  The app describes its UI and reacts to events.
 *
 * Two widget models coexist:
 *   - desktop widgets (cde_add_*) use absolute screen coordinates and are
 *     painted straight onto the desktop (legacy cde_demo);
 *   - window controls (cde_win_*) live inside a window's client area, use
 *     client-relative coordinates and are clipped to that window.  This is
 *     the model a normal GUI app should use.
 */

/* ---- event types ---- */
#define CDE_EVT_NONE        0
#define CDE_EVT_MOUSE_MOVE  1   /* mouse moved; x/y/buttons filled */
#define CDE_EVT_MOUSE_DOWN  2   /* left button pressed; widget under cursor */
#define CDE_EVT_MOUSE_UP    3   /* left button released */
#define CDE_EVT_CLICK       4   /* press+release over a widget */
#define CDE_EVT_KEY         5   /* key; ev.key = ASCII / special code */
#define CDE_EVT_LIST_SELECT 6   /* list row selected; ev.index, ev.widget */
#define CDE_EVT_QUIT        7   /* Esc / close requested: leave the desktop */
#define CDE_EVT_WIN_CLOSE   8   /* the [x] button of window ev.widget was hit */
#define CDE_EVT_WIN_MOVED   9   /* window ev.widget finished a title-bar drag */
#define CDE_EVT_MENU        10  /* menu item chosen; ev.tag = item tag */
#define CDE_EVT_WIN_RESIZED 11  /* client size changed; index = cw, key = ch */
#define CDE_EVT_EDIT_CHANGED 12 /* edit box text changed; widget = its id */
#define CDE_EVT_EDIT_SUBMIT  13 /* Enter pressed in an edit box */
#define CDE_EVT_WIN_MINIMIZED 14/* window ev.widget was minimised */
#define CDE_EVT_ICON_OPEN   15  /* a desktop icon was double-clicked */
#define CDE_EVT_TASKBAR     16  /* a taskbar window button was clicked */
#define CDE_EVT_START       17  /* the Start button was clicked (menu state
                                 * is in ev.index: 1 = opened, 0 = closed) */
#define CDE_EVT_WHEEL       18  /* mouse wheel turned; ev.index = signed
                                 * notches (positive = up), ev.widget = the
                                 * widget under the cursor (-1 = none),
                                 * ev.tag = window id (-1 = desktop) */
#define CDE_EVT_RCLICK      19  /* right button pressed: ev.widget = widget
                                 * under the cursor, ev.tag = window id
                                 * (-1 = desktop), ev.index = desktop icon
                                 * index (-1 = none), ev.x/ev.y = position */
#define CDE_EVT_POPUP_CLOSE 20  /* a popup menu closed: ev.index = 1 when an
                                 * item was chosen, 0 when it was dismissed */

/* ---- CDE user preferences (API 2.11) ---- */
#define CDE_FOLD_FULL       0   /* taskbar shows the complete window title */
#define CDE_FOLD_SHORT      1   /* taskbar folds long titles to a prefix */
#define CDE_FOLD_NUMBER     2   /* taskbar shows only a window number */

/* ---- widget kinds ---- */
#define CDE_W_BUTTON   1
#define CDE_W_LIST     2
#define CDE_W_LABEL    3   /* static text, never receives mouse events */
#define CDE_W_CHECK    4   /* checkbox; CLICK event's index = new state (0/1) */
#define CDE_W_RADIO    5   /* radio button; CLICK index = 1 (it stays on) */
#define CDE_W_EDIT     6   /* single-line text field with caret */
#define CDE_W_PROGRESS 7   /* progress bar; value via cde_win_progress_value */
#define CDE_W_GROUP    8   /* group box: border + caption, not clickable */

/* ---- widget looks (API 2.14) ----
 * A terminal wants the text console's palette, not the grey desktop one:
 * black paper, white output, a green "catos:/$" prompt.  The style sticks
 * to the control, so repaints and resizes keep it. */
#define CDE_STYLE_NORMAL 0
#define CDE_STYLE_TERM   1   /* list: black paper + green prompt lines
                              * edit: black field + green prompt */

/* ---- limits enforced by the core ---- */
#define CDE_MAX_WIDGETS   56
#define CDE_LIST_MAX      24
#define CDE_LABEL_MAX     40
#define CDE_TEXT_MAX      48

/* ---- windows ----
 * Client areas are capped: the frame (title bar, menu bar, status bar and
 * border) is added by the compositor.  CDE_MAX_WINS windows may exist. */
#define CDE_MAX_WINS      8

/* menu item flags */
#define CDE_MENU_SEP       0x01   /* separator line; label ignored */
#define CDE_MENU_DISABLED  0x02   /* greyed out, not selectable */
#define CDE_MENU_CHECKED   0x04   /* draw a check mark */

/* mouse button mask (matches mouse.h) */
#define CDE_BTN_LEFT    0x01
#define CDE_BTN_RIGHT   0x02
#define CDE_BTN_MIDDLE  0x04

/* one event handed to the GUI app */
typedef struct {
    int type;          /* CDE_EVT_* */
    int widget;        /* widget id, -1 when none */
    int tag;           /* app tag supplied at widget creation */
    int x, y;          /* mouse position (screen coords) */
    int buttons;       /* held button mask */
    int key;           /* ASCII / special code for CDE_EVT_KEY */
    int index;         /* selected row / new state / new client width */
} cde_event_t;

/* kernel-side core declarations (used by src/ce.c wrappers) */
int  cde_enter(const char *title);   /* 1 = desktop up, 0 = no graphics */
void cde_exit(void);

/* Window chrome theme (Phase 19): "classic" (square, Win95), "modern"
 * (rounded corners + gradient caption), "dark".  Applies live. */
int  cde_set_theme(const char *name);
const char *cde_theme_name(void);
int  cde_theme_count(void);
const char *cde_theme_at(int i);
int  cde_is_active(void);

/* ---- desktop widgets (legacy, absolute screen coordinates) ---- */
int  cde_add_button(int x, int y, int w, int h, const char *label, int tag);
int  cde_add_list(int x, int y, int w, int h, int tag);
int  cde_add_label(int x, int y, const char *text, int color);
int  cde_add_check(int x, int y, int w, int h, const char *label,
                   int checked, int tag);
int  cde_get_checked(int id);        /* current state of a checkbox */
void cde_progress(int x, int y, int w, int h, int pct);   /* 0..100 */
void cde_list_items(int id, const char **items, int n);
int  cde_poll_event(cde_event_t *ev);
void cde_redraw(void);

/* ---- windows ----
 * create: client area cw x ch; the frame is added by the compositor.
 * begin:  redirect the gfx primitives at the window's client buffer --
 *         (0,0) is the client-area top-left.  Call end() when done;
 *         cde_poll_event() resets the target anyway.
 */
int  cde_win_create(int x, int y, int cw, int ch, const char *title, int tag);
void cde_win_close(int id);
void cde_win_move(int id, int x, int y);
void cde_win_focus(int id);
int  cde_win_begin(int id);
void cde_win_end(void);
int  cde_win_count(void);
void cde_wins_free_all(void);

/* window chrome: resize / maximise / minimise.  Resizing reallocates the
 * client buffer (contents are lost, the app repaints) and emits
 * CDE_EVT_WIN_RESIZED. */
int  cde_win_resize(int id, int cw, int ch);
int  cde_win_maximize(int id);
int  cde_win_minimize(int id);
int  cde_win_is_maximized(int id);
int  cde_win_is_minimized(int id);

/* ---- window controls (client-relative coordinates) ---- */
int  cde_win_button(int win, int x, int y, int w, int h,
                    const char *label, int tag);
int  cde_win_label(int win, int x, int y, const char *text, int color);
int  cde_win_check(int win, int x, int y, int w, int h,
                   const char *label, int checked, int tag);
int  cde_win_radio(int win, int x, int y, int w, int h,
                   const char *label, int checked, int tag);
int  cde_win_edit(int win, int x, int y, int w, int h,
                  const char *text, int maxlen, int tag);
int  cde_win_list(int win, int x, int y, int w, int h, int tag);
int  cde_win_progress(int win, int x, int y, int w, int h, int pct);
void cde_win_group(int win, int x, int y, int w, int h, const char *label);
void cde_win_progress_value(int id, int pct);
int  cde_get_text(int id, char *buf, int max);   /* edit box contents */
void cde_set_text(int id, const char *text);     /* replace edit contents */
int  cde_focused_widget(void);      /* keyboard focus, 0 = none */

/* ---- menu bar / drop-down menus (part of the window frame) ----
 * menubar: "File|Edit|View" (max 3 menus).  menu_item: menu is 0-based.
 * Choosing an item emits CDE_EVT_MENU with the item's tag. */
int  cde_win_menubar(int win, const char *titles);
int  cde_win_menu_item(int win, int menu, const char *label,
                       int tag, int flags);

/* ---- status bar (part of the frame, below the client area) ---- */
void cde_win_status(int win, const char *text);

/* ---- desktop shell: icons, wallpaper, Start menu (API 2.8) ----
 *
 * A Win95-style shell needs three things the window model cannot express:
 * a wallpaper colour, icons that live on the desktop itself and a Start
 * button/menu owned by the shell.  The core draws and hit-tests all of
 * them; the app only registers the objects and receives events.
 *
 * Icons: kind is CDE_ICON_*, label is drawn under the icon.  A single
 * click emits CDE_EVT_CLICK (widget = icon id, tag = its tag), a second
 * click within half a second emits CDE_EVT_ICON_OPEN.  Icons are cleared
 * by cde_enter().
 *
 * Start menu: cde_start_button() labels the taskbar button (default "CDE"),
 * cde_start_clear() + cde_start_item() rebuild the popup, item tags come
 * back as CDE_EVT_MENU.  The core opens/closes the popup and reports the
 * transition as CDE_EVT_START.
 *
 * Taskbar window buttons are clickable: a click emits CDE_EVT_TASKBAR with
 * ev.widget = window id, ev.tag = its tag, ev.index = 1 when the click
 * minimised the window.  Clicking a minimised window restores it. */
#define CDE_ICON_COMPUTER 1
#define CDE_ICON_FOLDER   2
#define CDE_ICON_TERMINAL 3
#define CDE_ICON_EDITOR   4
#define CDE_ICON_APP      5

/* Start menu icon kinds (API 2.28 two-column Start menu) */
#ifndef CDE_START_ICON_PROGRAM
#define CDE_START_ICON_PROGRAM  0
#define CDE_START_ICON_COMPUTER 1
#define CDE_START_ICON_TERMINAL 2
#define CDE_START_ICON_EDITOR   3
#define CDE_START_ICON_FOLDER   4
#define CDE_START_ICON_SETTINGS 5
#define CDE_START_ICON_CALC     6
#define CDE_START_ICON_INFO     7
#define CDE_START_ICON_DOCS     8
#define CDE_START_ICON_PICTURES 9
#define CDE_START_ICON_MUSIC    10
#define CDE_START_ICON_GAMES    11
#define CDE_START_ICON_HELP     12
#define CDE_START_ICON_CONTROL  13
#define CDE_START_ICON_DEVICES  14
#define CDE_START_ICON_APP      15
#define CDE_START_ICON_MAX      15
#endif
#define CDE_START_SIDE_MAX 8

void cde_desktop_color(int color);      /* wallpaper (palette index) */
int  cde_desk_icon(int x, int y, int kind, const char *label, int tag);
void cde_desk_clear(void);                  /* remove all icons (refresh) */
int  cde_start_button(const char *label);
void cde_start_clear(void);
int  cde_start_item(const char *label, int tag, int flags);
int  cde_start_item_icon(const char *label, int tag, int icon, int flags);
int  cde_start_side_item(const char *label, int tag, int icon, int flags);
void cde_start_user(const char *name);
void cde_start_shutdown(const char *label, int tag);
void cde_start_programs(const char *label, int tag);
void cde_start_search(const char *hint);
/* API 2.29: pinned taskbar launchers from /etc/taskbar/*.cl.  Click emits
 * CDE_EVT_MENU with the item's tag, identical to a Start-menu entry. */
void cde_taskbar_clear(void);
int  cde_taskbar_item(const char *label, int tag, int icon);
int  cde_focused_win(void);             /* window with keyboard focus, -1 = none */
void cde_list_select(int id, int idx);  /* select a list row and scroll it into view */
void cde_focus_widget(int id);         /* give keyboard focus to a control */
void cde_list_scroll(int id, int top);  /* scroll without changing selection */
void cde_set_checked(int id, int v);    /* set a check/radio state + repaint */
void cde_widget_style(int id, int style);   /* CDE_STYLE_* look for a control */
void cde_set_prompt(int id, const char *text);  /* edit: green prompt prefix */

/* ---- context menus (API 2.12) --------------------------------------
 *
 * A context menu floats above every window and above the taskbar, so it
 * can never be clipped by the client area that opened it:
 *
 *     int id = ...;                       // window the click came from
 *     if (cde_popup_start(ev.x, ev.y)) {
 *         cde_popup_item("&Open",  101, 0);
 *         cde_popup_item("",       0,   CDE_MENU_SEP);
 *         cde_popup_item("&Delete",103, 0);
 *         cde_popup_show();               // draws it, returns immediately
 *     }
 *
 * The core then hit-tests the popup ahead of every other object.  A chosen
 * item emits CDE_EVT_MENU with its tag, a dismissed popup emits
 * CDE_EVT_POPUP_CLOSE; both are followed by CDE_EVT_POPUP_CLOSE so the app
 * can drop its "menu is open" state.  The popup is closed by the core. */
#define CDE_POPUP_MAX 12

int  cde_popup_start(int x, int y);     /* 1 = collecting items */
int  cde_popup_item(const char *label, int tag, int flags);
void cde_popup_show(void);
void cde_popup_close(void);
int  cde_popup_is_open(void);

/* ---- guest application windows (API 2.12) --------------------------
 *
 * A 320x200 desktop cannot host another 320x200 desktop, but it can host
 * the *screen* of a GUI program inside a window:
 *
 *     int host = cde_guest_begin(316, 168, "snake.ce");
 *     if (host >= 0) {
 *         api->exec(path, argc, argv);    // the guest draws on its own
 *         cde_guest_end();                // surface, we show a viewport
 *     }
 *
 * While a guest is attached, cde_enter() coming from the guest does NOT
 * reset the desktop: the guest draws into a private 320x200 surface that
 * the core blits into the host window, and any windows the guest creates
 * are layered on top like normal windows.  cde_exit() from the guest is a
 * no-op.  cde_guest_pan() scrolls the viewport (the guest surface is
 * larger than the window), so a wheel or drag can reveal the rest. */
int  cde_guest_begin(int cw, int ch, const char *title);  /* host win id */
/* retitle a window (e.g. "Terminal" -> "Run: snake.ce") */
void cde_win_title(int id, const char *title);
void cde_guest_end(void);
int  cde_guest_active(void);
int  cde_guest_owns_input(void);   /* 1 while a guest window is highlighted */
void cde_guest_pan(int dx, int dy);

/* ---- user preferences / wheel (API 2.11) ---- */
void cde_set_wheel_lines(int n);     /* rows per wheel notch, 1..8 */
int  cde_get_wheel_lines(void);
void cde_set_taskbar_fold(int mode); /* CDE_FOLD_* */
int  cde_get_taskbar_fold(void);
void cde_set_desktop_color(int color);
int  cde_get_desktop_color(void);
int  cde_set_resolution(int scale);  /* 1 = 320x200, 2 = SVGA 640x400;
                                      * -1 means unsupported by this GPU */
int  cde_get_resolution(void);
int  cde_mouse_wheel(void);          /* signed notches since last call */
int  cde_win_by_index(int index);    /* window id at taskbar slot index */
int  cde_wins_open_count(void);      /* number of open windows */

/* ---- taskbar clock helper (kernel) ---- */
const char *cde_time_text(void);

#endif
