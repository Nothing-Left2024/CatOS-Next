/*
 * dfm.c - "My Computer", the desktop's file manager.
 *
 * A window-scoped list of the current directory plus a File / Go menu bar.
 * Because every window owns an app_t session, several file managers can be
 * open at once, each with its own path and selection; `cur` points at the
 * one the event belongs to, and the macros below keep the body readable.
 *
 * What lives here:
 *   - navigation (open row / up / home / root / /dev) with absolute,
 *     normalised paths only
 *   - creating folders and files
 *   - renaming and deleting the selection (rename has its own small dialog)
 *   - a right-click context menu for a row and for the empty area
 *   - launching programs: double-click a .ce and the shell decides between
 *     a terminal window (console program) and a host window (GUI program)
 */
#include "desktop.h"

/* ---- session shorthand --------------------------------------------- */
#define w_fm        (cur->win)
#define fm_path     (cur->path)
#define fm_names    (cur->names)
#define fm_raw      (cur->raw)
#define fm_ptrs     (cur->ptrs)
#define fm_isdir    (cur->isdir)
#define fm_count    (cur->count)
#define fm_list     (cur->list)
#define fm_sel      (cur->sel)
#define fm_last_sel (cur->last_sel)
#define fm_last_tick (cur->last_tick)

static struct ls_buf ls_tmp;

/* ------------------------------------------------------------------ */
/* listing                                                             */
/* ------------------------------------------------------------------ */

static void fm_status(void) {
    if (w_fm < 0) return;
    char b[112];
    catos_api_t *api = CE_API();
    const char *p = fm_path;
    int n = slen(p);
    if (n > 26) p += n - 26;              /* show the tail of a deep path */
    scpy_n(b, p, 40);
    /* the mounted volume name is what tells /dev/hd0p1 apart from /dev/hd1p1 */
    if (api->fs_volume_name) {
        char vol[24];
        vol[0] = 0;
        api->fs_volume_name(vol, sizeof(vol));
        if (vol[0]) { scat(b, " @"); scat(b, vol); }
    }
    scat(b, "  ");
    app_uint(b, (unsigned)fm_count);
    scat(b, fm_count == 1 ? " item" : " items");
    if (fm_sel >= 0 && fm_sel < fm_count) {
        scat(b, "  [");
        scat(b, fm_raw[fm_sel]);
        scat(b, "]");
    }
    api->cde_win_status(w_fm, b);
}

void fm_load(const char *path) {
    catos_api_t *api = CE_API();
    char np[PATH_MAX + 32];
    scpy_n(np, path && path[0] ? path : USER_HOME, sizeof(np));
    path_clean(np);

    ls_tmp.n = 0;
    if (api->ls(np, ui_ls_cb, &ls_tmp) != 0) {
        /* Report a failed navigation and keep the previous valid directory
         * instead of silently falling back to "/". */
        char b[72];
        scpy(b, "Cannot open ");
        scat(b, np);
        if (w_fm >= 0) { api->cde_win_status(w_fm, b); api->cde_redraw(); }
        return;
    }
    scpy_n(fm_path, np, sizeof(fm_path));

    ls_sort(&ls_tmp);
    fm_count = ls_tmp.n;
    for (int i = 0; i < fm_count; i++) {
        scpy(fm_raw[i], ls_tmp.name[i]);
        scpy(fm_names[i], ls_tmp.name[i]);
        fm_isdir[i] = ls_tmp.dir[i];
        if (fm_isdir[i]) scat(fm_names[i], "/");
        fm_ptrs[i] = fm_names[i];
    }
    fm_sel = -1;
    fm_last_sel = -1;
    if (fm_list >= 0) api->cde_list_items(fm_list, fm_ptrs, fm_count);
    fm_status();
    api->cde_redraw();
}

int fm_selected(void) { return (fm_sel >= 0 && fm_sel < fm_count) ? fm_sel : -1; }

void fm_select(int row) {
    if (row < 0 || row >= fm_count) return;
    fm_sel = row;
    if (fm_list >= 0) CE_API()->cde_list_select(fm_list, row);
    fm_status();
    CE_API()->cde_redraw();
}

static char *fm_full_path(int row, char *out) {
    path_join(out, fm_path, fm_raw[row]);
    return out;
}

/* ------------------------------------------------------------------ */
/* navigation / creation                                               */
/* ------------------------------------------------------------------ */

void fm_open_row(int row) {
    if (row < 0 || row >= fm_count) return;
    char name[FS_NAME];
    scpy(name, fm_raw[row]);
    if (scmp(name, "..") == 0) { fm_up(); return; }
    if (scmp(name, ".") == 0) return;

    char np[PATH_MAX];
    path_join(np, fm_path, name);
    if (fm_isdir[row]) {
        /* /dev/hd0, /dev/hd0p1, ... are volume entry points: switch the
         * mounted volume and show its root in this window. */
        if (np[0] == '/' && np[1] == 'd' && np[2] == 'e' && np[3] == 'v' &&
            np[4] == '/' && np[5]) {
            if (CE_API()->fs_chdir && CE_API()->fs_chdir(np) == 0) {
                char dev[PATH_MAX];
                scpy(dev, np);
                fm_load("/");
                if (w_fm >= 0) {
                    char b[80];
                    scpy(b, "Opened ");
                    scat(b, dev);
                    CE_API()->cde_win_status(w_fm, b);
                    CE_API()->cde_redraw();
                }
            } else {
                if (w_fm >= 0) {
                    CE_API()->cde_win_status(w_fm, "No FAT volume on that device");
                    CE_API()->cde_redraw();
                }
            }
            return;
        }
        fm_load(np);
        return;
    }

    /* a .ce is a program: the shell decides how to give it a face */
    if (is_ce(name)) {
        if (run_ce_path(np)) return;
        CE_API()->cde_win_status(w_fm, "Not a runnable .ce file");
        CE_API()->cde_redraw();
        return;
    }
    ed_open(np);
}

void fm_up(void) {
    char np[PATH_MAX];
    scpy(np, fm_path);
    path_up(np);
    fm_load(np);
}

void fm_new_dir(void) {
    char np[PATH_MAX], name[16];
    for (int i = 0; i < 100; i++) {
        scpy(name, "NEWDIR");
        if (i) app_uint(name, (unsigned)(i + 1));
        path_join(np, fm_path, name);
        if (!CE_API()->file_exists(np)) break;
    }
    int rc = CE_API()->mkdir(np);
    fm_load(fm_path);
    CE_API()->cde_win_status(w_fm, rc == 0 ? "Folder created" : "mkdir failed");
    CE_API()->cde_redraw();
}

void fm_new_file(void) {
    char np[PATH_MAX], name[16];
    for (int i = 0; i < 100; i++) {
        scpy(name, "NEW");
        if (i) app_uint(name, (unsigned)(i + 1));
        scat(name, ".TXT");
        path_join(np, fm_path, name);
        if (!CE_API()->file_exists(np)) break;
    }
    int rc = CE_API()->touch(np);
    fm_load(fm_path);
    CE_API()->cde_win_status(w_fm, rc == 0 ? "File created" : "touch failed");
    CE_API()->cde_redraw();
}

void fm_delete(void) {
    int row = fm_selected();
    if (row < 0) { CE_API()->cde_win_status(w_fm, "Select an item first"); return; }
    char np[PATH_MAX];
    fm_full_path(row, np);
    if (scmp(fm_raw[row], "..") == 0) return;
    int rc = CE_API()->fs_rm(np, fm_isdir[row]);
    fm_load(fm_path);
    CE_API()->cde_win_status(w_fm, rc == 0 ? "Deleted" : "Delete failed");
    CE_API()->cde_redraw();
}

/* ------------------------------------------------------------------ */
/* window                                                              */
/* ------------------------------------------------------------------ */

void fm_open_path(const char *path) {
    catos_api_t *api = CE_API();
    app_t *save = cur;
    int slot = app_alloc(AK_FM);
    if (slot < 0) { api->write("No window slots left\n"); return; }
    cur = &apps[slot];
    fm_app = cur;
    /* cascade each new window so overlapping copies stay reachable */
    int off = (slot * 12) % 60;
    w_fm = api->cde_win_create(14 + off, 4 + off, FM_CW, FM_CH, "My Computer", 1);
    if (w_fm < 0) { app_free(cur); cur = save; return; }
    api->cde_win_menubar(w_fm, "File|Go");
    api->cde_win_menu_item(w_fm, 0, "&Open",        M_FM_OPEN,   0);
    api->cde_win_menu_item(w_fm, 0, "&Rename...",   M_FM_RENAME, 0);
    api->cde_win_menu_item(w_fm, 0, "&Delete",      M_FM_DELETE, 0);
    api->cde_win_menu_item(w_fm, 0, "",             0, CDE_MENU_SEP);
    api->cde_win_menu_item(w_fm, 0, "New &Folder",  M_FM_MKDIR,  0);
    api->cde_win_menu_item(w_fm, 0, "New &File",    M_FM_MKFILE, 0);
    api->cde_win_menu_item(w_fm, 0, "",             0, CDE_MENU_SEP);
    api->cde_win_menu_item(w_fm, 0, "&Close",       M_FM_CLOSE,  0);
    api->cde_win_menu_item(w_fm, 1, "&Up",          M_FM_UP,     0);
    api->cde_win_menu_item(w_fm, 1, "&Refresh",     M_FM_REFRESH,0);
    api->cde_win_menu_item(w_fm, 1, "",             0, CDE_MENU_SEP);
    api->cde_win_menu_item(w_fm, 1, "&Home",        M_FM_HOME,   0);
    api->cde_win_menu_item(w_fm, 1, "&Root",        M_FM_ROOT,   0);
    api->cde_win_menu_item(w_fm, 1, "/&dev",        M_FM_DEV,    0);

    /* the whole client area is the list: no button row any more */
    fm_list = api->cde_win_list(w_fm, 4, 4, FM_CW - 8, FM_CH - 8, TAG_FM_LIST);
    api->cde_win_status(w_fm, USER_HOME);
    fm_load(path);
    api->cde_focus_widget(fm_list);
    cur = save;
}

void fm_close(void) {
    if (w_fm < 0) return;
    CE_API()->cde_win_close(w_fm);
    app_t *a = cur;
    w_fm = -1;
    fm_list = -1;
    if (fm_app == a) fm_app = 0;
    app_free(a);
    if (cur == a) cur = &apps[0];
}

void fm_menu(int tag) {
    switch (tag) {
    case M_FM_OPEN:    fm_open_row(fm_sel); break;
    case M_FM_RENAME:  rn_open(); break;
    case M_FM_DELETE:  fm_delete(); break;
    case M_FM_MKDIR:   fm_new_dir(); break;
    case M_FM_MKFILE:  fm_new_file(); break;
    case M_FM_CLOSE:   fm_close(); break;
    case M_FM_UP:      fm_up(); break;
    case M_FM_REFRESH: fm_load(fm_path); break;
    case M_FM_HOME:    fm_load(USER_HOME); break;
    case M_FM_ROOT:    fm_load("/"); break;
    case M_FM_DEV:     fm_load("/dev"); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* context menu                                                        */
/* ------------------------------------------------------------------ */

/* row < 0 means "the empty area below the list" */
void fm_context_menu(int row, int x, int y) {
    if (!menu_open(x, y)) return;
    if (row >= 0 && row < fm_count) {
        char name[FS_NAME], full[PATH_MAX];
        scpy(name, fm_raw[row]);
        fm_full_path(row, full);
        int is_dir = fm_isdir[row];
        int prog = (!is_dir && is_ce(name)) ? file_kind(full) : -1;

        menu_item("&Open", CTX_FM_OPEN);
        if (prog == 0) menu_item("Run in &Terminal", CTX_FM_RUN);
        else if (prog == 1) menu_item("Run in &Window", CTX_FM_RUN);
        if (!is_dir && prog < 0 && !is_ce(name)) menu_item("&Edit", CTX_FM_EDIT);
        menu_sep();
        menu_item("&Rename...", CTX_FM_REN);
        menu_item("&Delete", CTX_FM_DEL);
        menu_sep();
        menu_item("New &Folder", CTX_FM_NEWDIR);
        menu_item("&Refresh", CTX_FM_REFRESH);
        menu_item("&Up", CTX_FM_UP);
    } else {
        menu_item("New &Folder", CTX_FM_NEWDIR);
        menu_item("New &File", CTX_FM_NEWFILE);
        menu_sep();
        menu_item("&Refresh", CTX_FM_REFRESH);
        menu_item("&Up", CTX_FM_UP);
        menu_item("&Home", CTX_FM_HOME);
    }
    menu_show();
}

/* ------------------------------------------------------------------ */
/* rename dialog                                                       */
/* ------------------------------------------------------------------ */

/* A tiny modal-ish window: one edit box, OK by Enter or File/OK.  It owns
 * its own session (AK_RN) and remembers which file manager opened it, so a
 * rename from a second My Computer window renames *that* window's file. */
#define rn_edit  (cur->edit)
#define rn_path  (cur->path)      /* source path */
#define rn_dir   (cur->epath)     /* source directory */

static int rn_owner_slot(app_t *a) { return (int)(a - &apps[0]); }

/* only one rename dialog at a time keeps the shell simple and honest */
static app_t *rn_find(void) {
    for (int i = 0; i < MAX_APP; i++)
        if (apps[i].used && apps[i].kind == AK_RN) return &apps[i];
    return 0;
}

int rn_is_open(void) { return rn_find() != 0; }

void rn_close(void) {
    app_t *a = rn_find();
    if (!a) return;
    app_t *prev = cur;
    cur = a;
    CE_API()->cde_win_close(cur->win);
    cur->win = -1;
    app_free(a);
    cur = (prev && prev != a && prev->used) ? prev : &apps[0];
}

void rn_open(void) {
    catos_api_t *api = CE_API();
    int row = fm_selected();
    app_t *fma = cur;
    if (row < 0) {
        CE_API()->cde_win_status(w_fm, "Select an item to rename");
        return;
    }
    if (scmp(fm_raw[row], "..") == 0) return;
    if (rn_is_open()) {
        app_t *old = rn_find();
        api->cde_win_focus(old->win);
        return;
    }

    /* capture the name BEFORE switching cur: fm_raw is a macro on cur, so
     * after app_alloc it would read the dialog's empty buffer */
    char leaf[FS_NAME];
    scpy(leaf, fm_raw[row]);

    app_t *save = cur;
    int slot = app_alloc(AK_RN);
    if (slot < 0) { api->write("No window slots left\n"); return; }
    cur = &apps[slot];
    cur->owner = rn_owner_slot(fma);
    scpy_n(rn_dir, fma->path, sizeof(rn_dir));
    scpy_n(rn_path, leaf, sizeof(rn_path));             /* leaf name */
    int off = (slot * 10) % 40;
    cur->win = api->cde_win_create(46 + off, 40, RN_CW, RN_CH, "Rename", 6);
    if (cur->win < 0) { app_free(cur); cur = save; return; }
    api->cde_win_menubar(cur->win, "File");
    api->cde_win_menu_item(cur->win, 0, "&OK",     M_RN_OK,     0);
    api->cde_win_menu_item(cur->win, 0, "&Cancel", M_RN_CANCEL, 0);
    api->cde_win_label(cur->win, 4, 4, "New name:", CDE_BLACK);
    rn_edit = api->cde_win_edit(cur->win, 4, 18, RN_CW - 8, 14,
                                rn_path, 40, TAG_RN_EDIT);
    api->cde_win_label(cur->win, 4, 38, "Enter = OK   Esc = Cancel", CDE_DARKGREY);
    api->cde_win_status(cur->win, rn_dir);
    api->cde_focus_widget(rn_edit);
    api->cde_redraw();
    cur = save;
}

void rn_confirm(void) {
    app_t *a = rn_find();
    if (!a) return;
    app_t *save = cur;
    cur = a;
    catos_api_t *api = CE_API();

    char name[64], dst[PATH_MAX], src[PATH_MAX];
    api->cde_get_text(rn_edit, name, sizeof(name));

    int bad = 0;
    if (!name[0]) bad = 1;
    else if (scmp(name, "..") == 0 || scmp(name, ".") == 0) bad = 2;
    for (int i = 0; name[i] && !bad; i++)
        if (name[i] == '/' || name[i] < 32) bad = 3;
    if (bad) {
        api->cde_win_status(a->win, bad == 1 ? "Enter a name" : "Invalid name");
        api->cde_redraw();
        cur = save;
        return;
    }

    /* the dialog keeps the old *leaf* name; the directory is stored
     * separately so a rename can never move a file across directories */
    path_join(src, rn_dir, rn_path);
    path_join(dst, rn_dir, name);
    if (scmp(src, dst) == 0) { rn_close(); cur = save; return; }

    app_t *fma = 0;
    if (a->owner >= 0 && a->owner < MAX_APP && apps[a->owner].used)
        fma = &apps[a->owner];

    int rc = api->fs_rename(src, dst);

    api->cde_win_close(a->win);
    a->win = -1;
    app_free(a);
    cur = (save != a && save && save->used) ? save : &apps[0];

    if (fma && fma->used && fma->win >= 0) {
        app_t *keep = cur;
        cur = fma;
        fm_load(fma->path);
        api->cde_win_status(fma->win, rc == 0 ? "Renamed" : "Rename failed");
        api->cde_redraw();
        cur = keep;
    }
}
