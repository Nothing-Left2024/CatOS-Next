/*
 * fontset.c - graphical system font changer.
 *
 * Lists .ttf files under /fonts/, writes the chosen one to /etc/font.cfg
 * in the form the kernel's ttf_apply() expects, and shows the active
 * configuration.  The change takes effect the next time a GUI program
 * enters CDE (gfx_enter_mode13h -> build_ui_font -> ttf_apply).
 *
 * Build:  sh extapp/build_ce.sh fontset.c
 * Run:    run /bin/fontset.ce
 */
#include "ce_abi.h"
#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

#define FS_CFG   "/etc/font.cfg"
#define FS_MAX   12
#define TAG_LIST 1
#define TAG_APPLY 2
#define TAG_RESET 3
#define TAG_CLOSE 4

static char  fs_names[FS_MAX][32];
static int   fs_n;
static int   fs_sel = -1;
static int   fv_list;

static void scopy(char *d, const char *s) { while ((*d++ = *s++)) ; }
static void scat(char *d, const char *s) { while (*d) d++; scopy(d, s); }

static void ls_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    (void)ud; (void)size;
    if (is_dir || fs_n >= FS_MAX || !name) return;
    int n = 0;
    while (name[n]) n++;
    if (n < 5 || n > 31) return;
    if (!(name[n-4] == '.' && name[n-3] == 't' &&
          name[n-2] == 't' && name[n-1] == 'f')) return;
    scopy(fs_names[fs_n], name);
    fs_n++;
}

static void status(catos_api_t *api, int w, const char *s) {
    api->cde_win_status(w, s);
    api->cde_redraw();
}

static void refresh_list(catos_api_t *api) {
    fs_n = 0;
    fs_sel = -1;
    api->ls("/fonts", ls_cb, 0);
    static const char *items[FS_MAX];
    if (fs_n == 0) {
        items[0] = "(no .ttf files in /fonts)";
        api->cde_list_items(fv_list, items, 1);
    } else {
        for (int i = 0; i < fs_n; i++) items[i] = fs_names[i];
        api->cde_list_items(fv_list, items, fs_n);
    }
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    if (!api->cde_enter("CatOS Font Changer")) return 1;

    int w = api->cde_win_create(2, 0, 240, 162, "System Font", 1);
    if (w < 0) { api->cde_exit(); return 1; }

    api->cde_win_menubar(w, "File");
    api->cde_win_menu_item(w, 0, "&Apply",  10, 0);
    api->cde_win_menu_item(w, 0, "&Reset",  11, 0);
    api->cde_win_menu_item(w, 0, "&Close",  12, 0);

    api->cde_win_label(w, 6, 2, "Select a TrueType font from /fonts:", CDE_BLACK);

    fv_list = api->cde_win_list(w, 6, 18, 150, 88, TAG_LIST);
    refresh_list(api);

    api->cde_win_button(w, 164, 22, 66, 18, "Apply",  TAG_APPLY);
    api->cde_win_button(w, 164, 46, 66, 18, "Reset",  TAG_RESET);
    api->cde_win_button(w, 164, 70, 66, 18, "Close",  TAG_CLOSE);

    /* Current config */
    static char cfg[160];
    int cn = api->cat(FS_CFG, cfg, (int)sizeof(cfg) - 1);
    if (cn > 0) cfg[cn] = 0;
    else scopy(cfg, "(none - built-in VGA face)");

    static char msg[180];
    scopy(msg, "Active: ");
    for (int i = 0, j = 8; cfg[i] && j < 168; i++) {
        if (cfg[i] == '\r' || cfg[i] == '\n') { msg[j++] = ' '; continue; }
        msg[j++] = cfg[i];
    }
    msg[0] = 0;
    { int j = 0; const char *p = cfg;
      while (*p && j < 168) msg[8 + j++] = (*p == '\r' || *p == '\n') ? ' ' : *p++;
      msg[8 + j] = 0; }
    api->cde_win_label(w, 6, 112, msg, CDE_DARKGREY);
    api->cde_win_label(w, 6, 126, "Changes apply after restarting the desktop", CDE_DARKGREY);

    status(api, w, "Pick a font, then Apply");
    api->cde_redraw();

    for (;;) {
        cde_event_t ev;
        if (!api->cde_poll_event(&ev)) continue;
        if (ev.type == CDE_EVT_QUIT) break;

        if (ev.type == CDE_EVT_LIST_SELECT && ev.widget == fv_list) {
            fs_sel = ev.index;
            status(api, w, fs_sel >= 0 && fs_sel < fs_n ? fs_names[fs_sel]
                                                       : "No font selected");
            continue;
        }

        if (ev.type == CDE_EVT_CLICK || ev.type == CDE_EVT_MENU) {
            int tag = ev.tag;
            if (tag == 10) tag = TAG_APPLY;
            if (tag == 11) tag = TAG_RESET;
            if (tag == 12) tag = TAG_CLOSE;

            if (tag == TAG_CLOSE) break;

            if (tag == TAG_RESET) {
                api->save(FS_CFG, "", 0);
                refresh_list(api);
                status(api, w, "Reset to built-in font");
                continue;
            }

            if (tag == TAG_APPLY) {
                if (fs_sel < 0 || fs_sel >= fs_n) {
                    status(api, w, "Select a font from the list first");
                    continue;
                }
                static char text[96];
                scopy(text, "file=/fonts/");
                scat(text, fs_names[fs_sel]);
                scat(text, "\nheight=10\n");
                int len = 0;
                while (text[len]) len++;
                if (api->save(FS_CFG, text, (uint32_t)len) != 0)
                    status(api, w, "Failed to write /etc/font.cfg");
                else {
                    scopy(msg, "Applied: ");
                    scat(msg, fs_names[fs_sel]);
                    status(api, w, msg);
                }
            }
        }
    }

    api->cde_exit();
    return 0;
}
