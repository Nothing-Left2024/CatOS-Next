#include "ce_abi.h"
#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/*
 * win_demo.c - CDE 0.10 showcase: two overlapping windows with a menu bar,
 * toolbar buttons, an editable text field, a scrolling list, check boxes,
 * radio buttons, a progress bar, a status bar and full window chrome
 * (minimise / maximise / close / resize).
 *
 * Controls are retained by the kernel: the app only creates them and reacts
 * to events, so the window can be dragged/resized while the UI stays intact.
 */

static void scpy(char *d, const char *s) { while ((*d++ = *s++)) ; }
static void scat(char *d, const char *s) {
    while (*d) d++;
    while ((*d++ = *s++)) ;
}

static const char *items[] = {
    "kernel.c", "paging.c", "proc.c", "syscall.c", "gfx.c", "cde.c",
    "mouse.c", "keyboard.c", "fat.c", "iso.c", "net.c", "shell.c"
};
#define NITEMS ((int)(sizeof(items) / sizeof(items[0])))

static void set_status(catos_api_t *api, int win, const char *msg) {
    char b[48];
    scpy(b, msg);
    api->cde_win_status(win, b);
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    if (!api->cde_enter("CatOS 0.10")) return 1;

    /* ---------------- main window ---------------- */
    int w1 = api->cde_win_create(4, 0, 212, 120, "Project - CDE Studio", 1);
    if (w1 < 0) { api->cde_exit(); return 1; }

    api->cde_win_menubar(w1, "File|Edit|Help");
    api->cde_win_menu_item(w1, 0, "&New",        10, 0);
    api->cde_win_menu_item(w1, 0, "&Open...",    11, 0);
    api->cde_win_menu_item(w1, 0, "&Save",       12, 0);
    api->cde_win_menu_item(w1, 0, "",           0, CDE_MENU_SEP);
    api->cde_win_menu_item(w1, 0, "E&xit",       19, 0);
    api->cde_win_menu_item(w1, 1, "&Undo",       20, CDE_MENU_DISABLED);
    api->cde_win_menu_item(w1, 1, "",           0, CDE_MENU_SEP);
    api->cde_win_menu_item(w1, 1, "Cu&t",        21, 0);
    api->cde_win_menu_item(w1, 1, "&Copy",       22, 0);
    api->cde_win_menu_item(w1, 2, "&About CDE",  40, 0);

    int b_new  = api->cde_win_button(w1, 4, 2, 50, 18, "New",  100);
    int b_open = api->cde_win_button(w1, 58, 2, 50, 18, "Open", 101);
    int b_save = api->cde_win_button(w1, 112, 2, 50, 18, "Save", 102);

    int ed_name = api->cde_win_edit(w1, 4, 22, 148, 18,
                                    "untitled.txt", 32, 200);
    int b_go = api->cde_win_button(w1, 156, 22, 52, 18, "Add", 103);

    int lst = api->cde_win_list(w1, 4, 42, 150, 74, 300);
    api->cde_list_items(lst, items, NITEMS);

    api->cde_win_group(w1, 158, 42, 50, 68, "Opts");
    int chk = api->cde_win_check(w1, 160, 60, 46, 16, "Auto", 1, 400);
    int r1  = api->cde_win_radio(w1, 160, 76, 46, 16, "Fast", 1, 401);
    int r2  = api->cde_win_radio(w1, 160, 92, 46, 16, "Safe", 0, 402);

    int prg = api->cde_win_progress(w1, 158, 112, 50, 8, 35);
    api->cde_win_status(w1, "Ready - pick a file");

    /* ---------------- inspector window ---------------- */
    int w2 = api->cde_win_create(218, 92, 96, 62, "Layer", 2);
    int ed_layer = -1;
    if (w2 >= 0) {
        ed_layer = api->cde_win_edit(w2, 4, 4, 88, 18, "layer1", 24, 500);
        api->cde_win_check(w2, 4, 24, 88, 16, "Visible", 1, 501);
        api->cde_win_button(w2, 4, 42, 42, 18, "OK", 510);
        api->cde_win_button(w2, 48, 42, 46, 18, "Close", 511);
    }
    /* the primary window owns the keyboard focus at startup */
    api->cde_win_focus(w1);
    (void)b_new; (void)b_open; (void)b_save; (void)b_go;
    (void)chk; (void)r1; (void)r2; (void)prg; (void)ed_name;

    int running = 1;
    int tick = 0;
    int pct = 35;

    cde_event_t ev;
    while (running) {
        if (!api->cde_poll_event(&ev)) {
            /* idle animation: keep the progress bar alive */
            if (++tick >= 40) {
                tick = 0;
                if (api->cde_checked(400)) {
                    pct += 5;
                    if (pct > 100) pct = 0;
                    api->cde_win_progress_value(prg, pct);
                }
            }
            continue;
        }

        switch (ev.type) {
        case CDE_EVT_QUIT:
            running = 0;
            break;

        case CDE_EVT_WIN_CLOSE:
            if (ev.widget == w2) { api->cde_win_close(w2); w2 = -1; }
            else running = 0;
            break;

        case CDE_EVT_WIN_MINIMIZED:
            set_status(api, w1, "Minimised - use the taskbar");
            break;

        case CDE_EVT_MENU:
            if (ev.tag == 19) running = 0;
            else if (ev.tag == 10) {
                set_status(api, w1, "New project");
                api->cde_set_text(ed_name, "untitled.txt");
            }
            else if (ev.tag == 11) set_status(api, w1, "Open...");
            else if (ev.tag == 12) set_status(api, w1, "Saved");
            else if (ev.tag == 21) set_status(api, w1, "Cut");
            else if (ev.tag == 22) set_status(api, w1, "Copy");
            else if (ev.tag == 40)
                set_status(api, w1, "CDE 0.10 - menus, controls, chrome");
            break;

        case CDE_EVT_CLICK:
            if (ev.tag == 100 || ev.tag == 101 || ev.tag == 102)
                set_status(api, w1, ev.tag == 100 ? "New file" :
                                   ev.tag == 101 ? "Open file" : "Saved");
            else if (ev.tag == 103) {
                char name[32];
                api->cde_get_text(ed_name, name, sizeof(name));
                set_status(api, w1, name[0] ? name : "empty name");
                if (name[0]) api->cde_set_text(ed_name, "untitled.txt");
            } else if (ev.tag == 400) {
                set_status(api, w1,
                           api->cde_checked(400) ? "Auto on" : "Auto off");
            } else if (ev.tag == 401 || ev.tag == 402) {
                set_status(api, w1, ev.tag == 401 ? "Mode: fast" : "Mode: safe");
            } else if (ev.widget == lst) {
                int i = ev.index;
                if (i >= 0 && i < NITEMS) {
                    char b[48];
                    scpy(b, "Selected "); scat(b, items[i]);
                    set_status(api, w1, b);
                }
            } else if (ev.tag == 510 || ev.tag == 511) {
                api->cde_win_close(w2); w2 = -1;
            }
            break;

        case CDE_EVT_LIST_SELECT:
            if (ev.index >= 0 && ev.index < NITEMS) {
                char b[48];
                scpy(b, "Selected "); scat(b, items[ev.index]);
                set_status(api, w1, b);
            }
            break;

        case CDE_EVT_EDIT_SUBMIT:
            if (ev.widget == ed_name) {
                char name[32];
                api->cde_get_text(ed_name, name, sizeof(name));
                if (name[0]) {
                    char b[48];
                    scpy(b, "Add: "); scat(b, name);
                    set_status(api, w1, b);
                }
            }
            break;

        case CDE_EVT_EDIT_CHANGED:
            if (ev.widget == ed_layer)
                set_status(api, w2, "Name edited");
            break;

        case CDE_EVT_WIN_RESIZED:
            if (ev.widget == w1)
                set_status(api, w1, "Resized window");
            break;

        default:
            break;
        }
    }

    api->cde_exit();
    return 0;
}
