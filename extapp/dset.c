/*
 * dset.c - the Settings window and the preferences file.
 *
 * Every control is a radio button; the current choice is mirrored live into
 * the kernel CDE core (and the mouse driver) as soon as it is clicked, and
 * Every change is written to ~/.cdeconf immediately (File/Save still works
 * as an explicit confirmation), so the next boot starts with the same look.
 */
#include "desktop.h"

#define CFG_PATH "/home/user/.cdeconf"
#define SET_CW   234
#define SET_CH   143

/* widget tags for the settings controls */
#define ST_WALL_BASE  700      /* +0..3 -> palette colour index table */
#define ST_MOUSE_BASE 710      /* +0..2 -> 1/2, 1/1, 2/1 */
#define ST_WHEEL_BASE 720      /* +0..3 -> 1,2,3,6 rows per notch */
#define ST_FOLD_BASE  730      /* +0..2 -> CDE_FOLD_* */
#define ST_RES_BASE   740      /* +0..1 -> scale 1, scale 2 */

static int cfg_wall = CDE_CYAN;
static int cfg_mouse = 1;      /* index into mouse presets */
static int cfg_wheel = 2;      /* index -> {1,2,3,6} */
static int cfg_fold  = CDE_FOLD_FULL;
static int cfg_res   = 1;      /* 1 or 2 */

static const int wall_colors[4] = { CDE_CYAN, CDE_BLUE, CDE_GREY, CDE_GREEN };
static const char *wall_names[4]  = { "Cyan", "Blue", "Grey", "Green" };
static const char *mouse_names[3] = { "Slow", "Normal", "Fast" };
static const char *wheel_names[4] = { "1", "2", "3", "6" };
static const int  wheel_vals[4]   = { 1, 2, 3, 6 };
static const char *fold_names[3]  = { "Full", "Short", "Number" };
static const char *res_names[2]   = { "320x200", "640x400" };

static void set_status(app_t *a, const char *s) {
    if (a && a->win >= 0) {
        CE_API()->cde_win_status(a->win, s);
        CE_API()->cde_redraw();
    }
}

void cfg_apply(void) {
    catos_api_t *api = CE_API();
    int num = 1, den = 1;
    if (cfg_mouse == 0) { num = 1; den = 2; }
    else if (cfg_mouse == 2) { num = 2; den = 1; }
    api->mouse_set_speed(num, den);
    api->cde_set_wheel_lines(wheel_vals[cfg_wheel]);
    api->cde_set_taskbar_fold(cfg_fold);
    api->cde_set_desktop_color(wall_colors[cfg_wall]);
    if (cfg_res >= 1 && cfg_res <= 2)
        api->cde_set_resolution(cfg_res);      /* -1 on plain VGA: ignore */
}

static void cfg_save(void) {
    catos_api_t *api = CE_API();
    char b[160];
    b[0] = 0;
    scat(b, "wall=");  app_uint(b, (unsigned)cfg_wall);  scat(b, "\n");
    scat(b, "mouse="); app_uint(b, (unsigned)cfg_mouse); scat(b, "\n");
    scat(b, "wheel="); app_uint(b, (unsigned)cfg_wheel); scat(b, "\n");
    scat(b, "fold=");  app_uint(b, (unsigned)cfg_fold);  scat(b, "\n");
    scat(b, "res=");   app_uint(b, (unsigned)cfg_res);   scat(b, "\n");
    api->save(CFG_PATH, b, slen(b));
}

/* parse "key=value\n" lines written by cfg_save() */
static int cfg_int(const char *buf, const char *key, int dflt) {
    const char *p = buf;
    while (p && *p) {
        int k = 0;
        while (p[k] && p[k] == key[k]) k++;
        if (key[k] == 0 && p[k] == '=') {
            int v = 0, digits = 0;
            p += k + 1;
            while (*p >= '0' && *p <= '9') { v = v * 10 + (*p - '0'); p++; digits++; }
            if (digits) return v;
        }
        while (*p && *p != '\n') p++;
        if (*p) p++;
    }
    return dflt;
}

void cfg_load(void) {
    catos_api_t *api = CE_API();
    static char b[256];
    b[0] = 0;
    if (api->cat(CFG_PATH, b, sizeof(b)) <= 0) return;
    int w  = cfg_int(b, "wall", cfg_wall);
    int m  = cfg_int(b, "mouse", cfg_mouse);
    int wh = cfg_int(b, "wheel", cfg_wheel);
    int f  = cfg_int(b, "fold", cfg_fold);
    int r  = cfg_int(b, "res", cfg_res);
    if (w >= 0 && w < 4) cfg_wall = w;
    if (m >= 0 && m < 3) cfg_mouse = m;
    if (wh >= 0 && wh < 4) cfg_wheel = wh;
    if (f >= CDE_FOLD_FULL && f <= CDE_FOLD_NUMBER) cfg_fold = f;
    if (r >= 1 && r <= 2) cfg_res = r;
}

static app_t *set_find(void) {
    for (int i = 0; i < MAX_APP; i++)
        if (apps[i].used && apps[i].kind == AK_SET) return &apps[i];
    return 0;
}

void set_open(void) {
    catos_api_t *api = CE_API();
    app_t *existing = set_find();
    if (existing) { api->cde_win_focus(existing->win); return; }

    app_t *save = cur;
    int slot = app_alloc(AK_SET);
    if (slot < 0) { api->write("No window slots left\n"); return; }
    cur = &apps[slot];
    int off = (slot * 10) % 40;
    int w = api->cde_win_create(30 + off, 0, SET_CW, SET_CH, "Settings", 5);
    cur->win = w;
    if (w < 0) { app_free(cur); cur = save; return; }
    api->cde_win_menubar(w, "File");
    api->cde_win_menu_item(w, 0, "&Save",  M_SET_SAVE,  0);
    api->cde_win_menu_item(w, 0, "&Close", M_SET_CLOSE, 0);

    api->cde_win_label(w, 4, 1, "Wallpaper", CDE_BLACK);
    for (int i = 0; i < 4; i++)
        cur->set_wall[i] = api->cde_win_radio(w, 4 + i * 57, 14, 55, 12,
            wall_names[i], cfg_wall == i, ST_WALL_BASE + i);

    api->cde_win_label(w, 4, 30, "Mouse", CDE_BLACK);
    for (int i = 0; i < 3; i++)
        cur->set_mouse[i] = api->cde_win_radio(w, 4 + i * 76, 43, 74, 12,
            mouse_names[i], cfg_mouse == i, ST_MOUSE_BASE + i);

    api->cde_win_label(w, 4, 59, "Wheel rows", CDE_BLACK);
    for (int i = 0; i < 4; i++)
        cur->set_wheel[i] = api->cde_win_radio(w, 4 + i * 57, 72, 55, 12,
            wheel_names[i], cfg_wheel == i, ST_WHEEL_BASE + i);

    api->cde_win_label(w, 4, 88, "Taskbar names", CDE_BLACK);
    for (int i = 0; i < 3; i++)
        cur->set_fold[i] = api->cde_win_radio(w, 4 + i * 76, 101, 74, 12,
            fold_names[i], cfg_fold == i, ST_FOLD_BASE + i);

    api->cde_win_label(w, 4, 117, "Resolution", CDE_BLACK);
    for (int i = 0; i < 2; i++)
        cur->set_res[i] = api->cde_win_radio(w, 4 + i * 112, 130, 110, 12,
            res_names[i], cfg_res == i + 1, ST_RES_BASE + i);

    set_status(cur, "changes auto-save to ~/.cdeconf");
    cur = save;
}

void set_close(void) {
    app_t *a = set_find();
    if (!a) return;
    app_t *prev = cur;
    cur = a;
    CE_API()->cde_win_close(a->win);
    a->win = -1;
    app_free(a);
    cur = (prev && prev != a && prev->used) ? prev : &apps[0];
}

void set_menu(int tag) {
    switch (tag) {
    case M_SET_SAVE:  cfg_save(); set_status(cur, "settings saved"); break;
    case M_SET_CLOSE: set_close(); break;
    default: break;
    }
}

/* a radio click: deselect its whole group, then apply the chosen value */
void set_click(app_t *a, int tag) {
    catos_api_t *api = CE_API();
    int grp = tag / 10, idx = tag % 10;
    int *ids = 0, n = 0;
    if (grp == ST_WALL_BASE / 10)       { ids = a->set_wall;  n = 4; }
    else if (grp == ST_MOUSE_BASE / 10) { ids = a->set_mouse; n = 3; }
    else if (grp == ST_WHEEL_BASE / 10) { ids = a->set_wheel; n = 4; }
    else if (grp == ST_FOLD_BASE / 10)  { ids = a->set_fold;  n = 3; }
    else if (grp == ST_RES_BASE / 10)   { ids = a->set_res;   n = 2; }
    if (!ids || idx < 0 || idx >= n) return;
    for (int i = 0; i < n; i++) api->cde_set_checked(ids[i], i == idx);

    if (grp == ST_WALL_BASE / 10) {
        cfg_wall = idx;
        api->cde_set_desktop_color(wall_colors[idx]);
        set_status(a, wall_names[idx]);
    } else if (grp == ST_MOUSE_BASE / 10) {
        cfg_mouse = idx;
        int num = 1, den = 1;
        if (idx == 0) { num = 1; den = 2; } else if (idx == 2) { num = 2; den = 1; }
        api->mouse_set_speed(num, den);
        set_status(a, mouse_names[idx]);
    } else if (grp == ST_WHEEL_BASE / 10) {
        cfg_wheel = idx;
        api->cde_set_wheel_lines(wheel_vals[idx]);
        set_status(a, "wheel rows updated");
    } else if (grp == ST_FOLD_BASE / 10) {
        cfg_fold = idx;
        api->cde_set_taskbar_fold(idx);
        set_status(a, fold_names[idx]);
    } else if (grp == ST_RES_BASE / 10) {
        int scale = idx + 1;
        if (api->cde_set_resolution(scale) == 0) {
            cfg_res = scale;
            set_status(a, res_names[idx]);
        } else {
            /* plain VGA cannot switch: restore the visible radio state */
            api->cde_set_checked(ids[idx], 0);
            api->cde_set_checked(ids[cfg_res - 1], 1);
            set_status(a, "640x400 needs SVGA");
            return;                       /* nothing changed: no need to save */
        }
    }
    /* Persist immediately: a preference that is only written by File/Save is
     * lost the moment the user closes the window or shuts the desktop down. */
    cfg_save();
}
