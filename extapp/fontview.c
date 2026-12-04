/*
 * fontview.c - graphical preview of the font currently used by the desktop.
 *
 * The kernel rasterises /etc/font.cfg's .ttf into the UI font table that
 * gfx_text() draws with.  This window shows a specimen sheet from that
 * table, plus the fonts available in /fonts/ so you can see what a font
 * changer has to work with.
 *
 * Build:  sh extapp/build_ce.sh fontview.c
 * Run:    run /bin/fontview.ce       (or spawn it from the desktop)
 */
#include "ce_abi.h"
#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

#define FV_W 234
#define FV_H 150
#define FV_MAX 12

static char  fv_names[FV_MAX][32];
static int   fv_n;
static int   fv_sel = -1;

static void scopy(char *d, const char *s) { while ((*d++ = *s++)) ; }

static void ls_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    (void)ud;
    if (is_dir || fv_n >= FV_MAX || !name) return;
    int n = 0;
    while (name[n]) n++;
    if (n < 5 || n > 31) return;
    if (!(name[n-4] == '.' && name[n-3] == 't' &&
          name[n-2] == 't' && name[n-1] == 'f')) return;
    scopy(fv_names[fv_n], name);
    fv_n++;
    (void)size;
}

static void status(catos_api_t *api, int w, const char *s) {
    api->cde_win_status(w, s);
    api->cde_redraw();
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    if (!api->cde_enter("CatOS Font Preview")) return 1;

    int w = api->cde_win_create(2, 0, FV_W, FV_H, "Font Preview", 1);
    if (w < 0) { api->cde_exit(); return 1; }

    api->cde_win_menubar(w, "File");
    api->cde_win_menu_item(w, 0, "&Refresh", 10, 0);
    api->cde_win_menu_item(w, 0, "&Close",   11, 0);

    api->cde_win_button(w, 4,   2, 52, 16, "Refresh", 20);
    api->cde_win_button(w, 172, 2, 52, 16, "Close",   21);

    /* Specimen lines drawn with the font the kernel is currently using. */
    api->cde_win_label(w, 6, 26, "UPPERCASE  ABCDEFGHIJKLMNOPQRSTUVWXYZ", CDE_BLACK);
    api->cde_win_label(w, 6, 40, "lowercase  abcdefghijklmnopqrstuvwxyz", CDE_BLACK);
    api->cde_win_label(w, 6, 54, "numbers    0123456789", CDE_BLACK);
    api->cde_win_label(w, 6, 68, "symbols    !?@#$%^&*()", CDE_BLACK);
    api->cde_win_label(w, 6, 86, "The quick brown fox jumps over the lazy dog", CDE_BLACK);

    /* What /etc/font.cfg points at right now. */
    static char cfg[160];
    int cn = api->cat("/etc/font.cfg", cfg, (int)sizeof(cfg) - 1);
    if (cn > 0) cfg[cn] = 0;
    else { scopy(cfg, "(built-in VGA face)"); }

    static char msg[100];
    scopy(msg, "Active: ");
    int j = 0;
    for (int i = 0; cfg[i] && j < 88; i++)
        if (cfg[i] != '\r' && cfg[i] != '\n') msg[8 + j++] = cfg[i];
    msg[8 + j] = 0;
    api->cde_win_label(w, 6, 104, msg, CDE_DARKGREY);

    fv_n = 0;
    api->ls("/fonts", ls_cb, 0);
    api->cde_win_label(w, 6, 118,
        fv_n ? "Font files listed on the right in Font Changer" :
               "No .ttf files in /fonts - using built-in face", CDE_DARKGREY);

    status(api, w, "Close with Esc or the Close button");
    api->cde_redraw();

    for (;;) {
        cde_event_t ev;
        if (!api->cde_poll_event(&ev)) continue;
        if (ev.type == CDE_EVT_QUIT) break;
        if (ev.type == CDE_EVT_CLICK || ev.type == CDE_EVT_MENU) {
            if (ev.tag == 20 || ev.tag == 10) {
                fv_n = 0;
                api->ls("/fonts", ls_cb, 0);
                status(api, w, "Font list refreshed");
            } else if (ev.tag == 21 || ev.tag == 11) {
                break;
            }
        }
    }

    api->cde_exit();
    return 0;
}
