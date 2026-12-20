/*
 * dedit.c - the desktop text Editor and its Save As dialog.
 *
 * The editor is a fixed 64x76 character buffer per window: the file manager
 * opens one window per file, so a session's buffer never has to be swapped
 * out.  Ctrl+S saves, and a NEW document (no path yet) asks for a directory
 * and a name first instead of silently writing /untitled.txt.
 */
#include "desktop.h"

/* ---- session shorthand --------------------------------------------- */
#define w_edit      (cur->win)
#define ed_lines    (cur->elines)
#define ed_path     (cur->epath)
#define ed_nlines   (cur->enlines)
#define ed_cx       (cur->ecx)
#define ed_cy       (cur->ecy)
#define ed_top      (cur->etop)
#define ed_left     (cur->eleft)
#define ed_modified (cur->emodified)
#define ed_cw       (cur->ecw)
#define ed_ch       (cur->ech)

#define w_save      (cur->win)
#define sa_dir      (cur->path)
#define sa_names    (cur->names)
#define sa_ptrs     (cur->ptrs)
#define sa_count    (cur->count)
#define sa_list     (cur->list)
#define sa_edit     (cur->edit)
#define sa_sel      (cur->sel)
#define sa_last_sel (cur->last_sel)
#define sa_last_tick (cur->last_tick)

static char ed_file[8192];       /* one synchronous file read / write */

/* ------------------------------------------------------------------ */
/* geometry / painting                                                 */
/* ------------------------------------------------------------------ */

static int ed_rows(void) {
    int r = (ed_ch - 4) / 9;
    if (r < 1) r = 1;
    if (r > ED_LINES) r = ED_LINES;
    return r;
}

static int ed_vis_cols(void) {
    int c = (ed_cw - 8) / CHAR_W;
    if (c < 1) c = 1;
    if (c > ED_COLS) c = ED_COLS;
    return c;
}

static void ed_status(void) {
    if (w_edit < 0) return;
    char b[72];
    scpy(b, ed_path[0] ? ed_path : "(new file)");
    if (ed_modified) scat(b, " *");
    CE_API()->cde_win_status(w_edit, b);
}

static void ed_visible(void) {
    int rows = ed_rows(), cols = ed_vis_cols();
    if (ed_cy < ed_top) ed_top = ed_cy;
    if (ed_cy >= ed_top + rows) ed_top = ed_cy - rows + 1;
    if (ed_top < 0) ed_top = 0;
    if (ed_cx < ed_left) ed_left = ed_cx;
    if (ed_cx >= ed_left + cols) ed_left = ed_cx - cols + 1;
    if (ed_left < 0) ed_left = 0;
}

void ed_render(void) {
    catos_api_t *api = CE_API();
    if (w_edit < 0) return;
    ed_visible();
    api->cde_win_begin(w_edit);
    api->gfx_fill_rect(0, 0, ed_cw, ed_ch, CDE_WHITE);
    int rows = ed_rows(), cols = ed_vis_cols();
    for (int r = 0; r < rows; r++) {
        int ln = ed_top + r;
        if (ln >= ed_nlines) break;
        char tmp[ED_COLS + 1];
        int n = 0;
        for (int c = ed_left; c < ed_left + cols && ed_lines[ln][c]; c++)
            tmp[n++] = ed_lines[ln][c];
        tmp[n] = 0;
        if (n) api->gfx_text(4, 2 + r * 9, CDE_BLACK, tmp);
    }
    int cy = 2 + (ed_cy - ed_top) * 9;
    int cx = 4 + (ed_cx - ed_left) * CHAR_W;
    if (cy >= 0 && cy < ed_ch - 2)
        api->gfx_vline(cx, cy, 9, CDE_BLACK);
    api->cde_win_end();
    api->cde_redraw();
}

/* ------------------------------------------------------------------ */
/* load / save                                                         */
/* ------------------------------------------------------------------ */

static void ed_reset(const char *path) {
    scpy_n(ed_path, path ? path : "", sizeof(ed_path));
    ed_nlines = 1;
    ed_cx = ed_cy = ed_top = ed_left = 0;
    ed_modified = 0;
    for (int i = 0; i < ED_LINES; i++) ed_lines[i][0] = 0;
}

static void ed_load(const char *path) {
    ed_reset(path);
    if (ed_path[0] && CE_API()->file_exists(ed_path)) {
        int n = CE_API()->cat(ed_path, ed_file, (int)sizeof(ed_file));
        if (n > 0) {
            int li = 0, ci = 0;
            for (int i = 0; i < n && li < ED_LINES; i++) {
                char c = ed_file[i];
                if (c == '\r') continue;
                if (c == '\n') {
                    ed_lines[li][ci] = 0;
                    li++; ci = 0;
                    if (li < ED_LINES) ed_lines[li][0] = 0;
                    continue;
                }
                if (ci < ED_COLS) { ed_lines[li][ci++] = c; ed_lines[li][ci] = 0; }
            }
            ed_nlines = li + 1;
            if (ed_nlines > ED_LINES) ed_nlines = ED_LINES;
        }
    }
    ed_status();
}

static void ed_save_to(const char *path) {
    catos_api_t *api = CE_API();
    if (w_edit < 0 || !path || !path[0]) return;
    scpy_n(ed_path, path, sizeof(ed_path));
    int n = 0;
    for (int i = 0; i < ed_nlines; i++) {
        int l = slen(ed_lines[i]);
        if (n + l + 1 >= (int)sizeof(ed_file)) break;
        for (int k = 0; k < l; k++) ed_file[n++] = ed_lines[i][k];
        ed_file[n++] = '\n';
    }
    int rc = api->save(ed_path, ed_file, (unsigned)n);
    if (rc == 0) {
        ed_modified = 0;
        char msg[72];
        scpy(msg, "Saved ");
        scat(msg, ed_path);
        api->cde_win_status(w_edit, msg);
    } else {
        api->cde_win_status(w_edit, "Save failed");
    }
    ed_render();
}

/* a NEW document has no path: ask for a directory + name */
static void ed_save(void) {
    if (w_edit < 0) return;
    if (!ed_path[0]) { sa_open(); return; }
    ed_save_to(ed_path);
}

/* ------------------------------------------------------------------ */
/* editing                                                             */
/* ------------------------------------------------------------------ */

static void ed_insert(char ch) {
    char *ln = ed_lines[ed_cy];
    int l = slen(ln);
    if (l >= ED_COLS) return;
    for (int i = l; i >= ed_cx; i--) ln[i + 1] = ln[i];
    ln[ed_cx] = ch;
    ed_cx++;
    ed_modified = 1;
}

static void ed_newline(void) {
    if (ed_nlines >= ED_LINES) return;
    char *ln = ed_lines[ed_cy];
    int l = slen(ln);
    char tail[ED_COLS + 1];
    int ti = 0;
    for (int i = ed_cx; i <= l && ti < ED_COLS; i++) tail[ti++] = ln[i];
    tail[ti] = 0;
    for (int i = ed_nlines; i > ed_cy + 1; i--)
        scpy(ed_lines[i], ed_lines[i - 1]);
    ed_nlines++;
    ln[ed_cx] = 0;
    scpy(ed_lines[ed_cy + 1], tail);
    ed_cy++; ed_cx = 0;
    ed_modified = 1;
}

static void ed_backspace(void) {
    char *ln = ed_lines[ed_cy];
    int l = slen(ln);
    if (ed_cx > 0) {
        for (int i = ed_cx - 1; i < l; i++) ln[i] = ln[i + 1];
        ed_cx--;
        ed_modified = 1;
    } else if (ed_cy > 0) {
        int pl = slen(ed_lines[ed_cy - 1]);
        if (pl + l < ED_COLS) {
            scat(ed_lines[ed_cy - 1], ln);
            for (int i = ed_cy; i < ed_nlines - 1; i++)
                scpy(ed_lines[i], ed_lines[i + 1]);
            ed_nlines--; ed_cy--; ed_cx = pl;
            ed_modified = 1;
        }
    }
}

static void ed_delete(void) {
    char *ln = ed_lines[ed_cy];
    int l = slen(ln);
    if (ed_cx < l) {
        for (int i = ed_cx; i < l; i++) ln[i] = ln[i + 1];
        ed_modified = 1;
    } else if (ed_cy + 1 < ed_nlines) {
        if (l + slen(ed_lines[ed_cy + 1]) < ED_COLS) {
            scat(ln, ed_lines[ed_cy + 1]);
            for (int i = ed_cy + 1; i < ed_nlines - 1; i++)
                scpy(ed_lines[i], ed_lines[i + 1]);
            ed_nlines--;
            ed_modified = 1;
        }
    }
}

void ed_key(int k) {
    if (w_edit < 0) return;
    catos_api_t *api = CE_API();
    if (api->cde_focused_win() != w_edit) return;
    if (k == 19) { ed_save(); return; }               /* ^S */
    int l = slen(ed_lines[ed_cy]);
    if (k == 0x102) {                                 /* left */
        if (ed_cx > 0) ed_cx--;
        else if (ed_cy > 0) { ed_cy--; ed_cx = slen(ed_lines[ed_cy]); }
    } else if (k == 0x103) {                          /* right */
        if (ed_cx < l) ed_cx++;
        else if (ed_cy + 1 < ed_nlines) { ed_cy++; ed_cx = 0; }
    } else if (k == 0x100) {                          /* up */
        if (ed_cy > 0) ed_cy--;
        if (ed_cx > slen(ed_lines[ed_cy])) ed_cx = slen(ed_lines[ed_cy]);
    } else if (k == 0x101) {                          /* down */
        if (ed_cy + 1 < ed_nlines) ed_cy++;
        if (ed_cx > slen(ed_lines[ed_cy])) ed_cx = slen(ed_lines[ed_cy]);
    } else if (k == 0x104) ed_cx = 0;                 /* home */
    else if (k == 0x105) ed_cx = l;                   /* end */
    else if (k == 0x108) {                            /* page up */
        ed_cy -= ed_rows();
        if (ed_cy < 0) ed_cy = 0;
        if (ed_cx > slen(ed_lines[ed_cy])) ed_cx = slen(ed_lines[ed_cy]);
    } else if (k == 0x109) {                          /* page down */
        ed_cy += ed_rows();
        if (ed_cy >= ed_nlines) ed_cy = ed_nlines - 1;
        if (ed_cx > slen(ed_lines[ed_cy])) ed_cx = slen(ed_lines[ed_cy]);
    } else if (k == 0x106) ed_delete();
    else if (k == '\n') ed_newline();
    else if (k == 8) ed_backspace();
    else if (k >= 32 && k < 127) ed_insert((char)k);
    else return;
    if (ed_modified) ed_status();
    ed_render();
}

void ed_resize(int cw, int ch) {
    ed_cw = cw > 0 ? cw : ED_CW;
    ed_ch = ch > 0 ? ch : ED_CH;
    ed_render();
}

void ed_wheel(int rows) {
    ed_top -= rows;
    if (ed_top < 0) ed_top = 0;
    if (ed_top >= ed_nlines) ed_top = ed_nlines - 1;
    if (ed_top < 0) ed_top = 0;
    ed_render();
}

/* ------------------------------------------------------------------ */
/* window                                                              */
/* ------------------------------------------------------------------ */

void ed_open(const char *path) {
    catos_api_t *api = CE_API();
    app_t *save = cur;
    int slot = app_alloc(AK_ED);
    if (slot < 0) { api->write("No window slots left\n"); return; }
    cur = &apps[slot];
    int off = (slot * 12) % 60;
    w_edit = api->cde_win_create(8 + off, 0 + off, ED_CW, ED_CH, "Editor", 3);
    if (w_edit < 0) { app_free(cur); cur = save; return; }
    ed_cw = ED_CW; ed_ch = ED_CH;
    api->cde_win_menubar(w_edit, "File");
    api->cde_win_menu_item(w_edit, 0, "&New",        M_ED_NEW,    0);
    api->cde_win_menu_item(w_edit, 0, "&Save  ^S",   M_ED_SAVE,   0);
    api->cde_win_menu_item(w_edit, 0, "Save &As...", M_ED_SAVEAS, 0);
    api->cde_win_menu_item(w_edit, 0, "&Reload",     M_ED_RELOAD, 0);
    api->cde_win_menu_item(w_edit, 0, "",            0, CDE_MENU_SEP);
    api->cde_win_menu_item(w_edit, 0, "&Close",      M_ED_CLOSE,  0);
    ed_load(path && path[0] ? path : "");
    ed_render();
    api->cde_win_focus(w_edit);
    cur = save;
}

void ed_close(void) {
    if (w_edit < 0) return;
    CE_API()->cde_win_close(w_edit);
    app_t *a = cur;
    w_edit = -1;
    app_free(a);
    if (cur == a) cur = &apps[0];
}

void ed_menu(int tag) {
    switch (tag) {
    case M_ED_NEW:
        if (w_edit >= 0) { ed_load(""); ed_render(); }
        else ed_open("");
        break;
    case M_ED_SAVE:    ed_save(); break;
    case M_ED_SAVEAS:  sa_open(); break;
    case M_ED_RELOAD:  if (w_edit >= 0) { ed_load(ed_path); ed_render(); } break;
    case M_ED_CLOSE:   ed_close(); break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* Save As                                                             */
/* ------------------------------------------------------------------ */

static void sa_load(void) {
    catos_api_t *api = CE_API();
    struct ls_buf b;
    b.n = 0;
    if (api->ls(sa_dir, ui_lsdirs_cb, &b) != 0) {
        scpy(sa_dir, USER_HOME);
        b.n = 0;
        api->ls(sa_dir, ui_lsdirs_cb, &b);
    }
    ls_sort(&b);
    sa_count = b.n;
    for (int i = 0; i < sa_count; i++) {
        scpy(sa_names[i], b.name[i]);
        sa_ptrs[i] = sa_names[i];
    }
    if (sa_list >= 0) api->cde_list_items(sa_list, sa_ptrs, sa_count);
    api->cde_win_status(w_save, sa_dir);
    api->cde_redraw();
}

void sa_refresh(void) { sa_load(); }

void sa_enter(int row) {
    if (row < 0 || row >= sa_count) return;
    char name[FS_NAME];
    scpy(name, sa_names[row]);
    int l = slen(name);
    if (l && name[l - 1] == '/') name[l - 1] = 0;
    if (scmp(name, "..") == 0) {
        path_up(sa_dir);
    } else {
        char t[PATH_MAX];
        path_join(t, sa_dir, name);
        scpy_n(sa_dir, t, sizeof(sa_dir));
    }
    sa_load();
}

static app_t *sa_find(void) {
    for (int i = 0; i < MAX_APP; i++)
        if (apps[i].used && apps[i].kind == AK_SA) return &apps[i];
    return 0;
}

void sa_confirm(void) {
    catos_api_t *api = CE_API();
    char name[64], full[PATH_MAX + 32], t[PATH_MAX + 32];
    api->cde_get_text(sa_edit, name, sizeof(name));
    if (!name[0]) {
        api->cde_win_status(w_save, "Enter a file name");
        api->cde_redraw();
        return;
    }
    for (int i = 0; name[i]; i++)
        if (name[i] == '/' || name[i] < 32) {
            api->cde_win_status(w_save, "Name must not contain /");
            api->cde_redraw();
            return;
        }
    scpy(t, sa_dir);
    if (slen(t) > 1) scat(t, "/");
    scat(t, name);
    path_clean(t);
    scpy_n(full, t, sizeof(full));
    if (api->file_exists(full)) {
        api->cde_win_status(w_save, "File exists - choose another name");
        api->cde_redraw();
        return;
    }
    /* save into the editor that opened this dialog, not into the dialog */
    app_t *sa = cur;
    app_t *ed = (sa->owner >= 0 && sa->owner < MAX_APP && apps[sa->owner].used)
                ? &apps[sa->owner] : 0;
    sa_close();
    if (ed) {
        app_t *keep = cur;
        cur = ed;
        ed_save_to(full);
        api->cde_win_focus(ed->win);
        cur = keep;
    }
}

void sa_open(void) {
    catos_api_t *api = CE_API();
    if (sa_find()) { api->cde_win_focus(sa_find()->win); return; }
    app_t *ed = cur;                    /* invoking editor */
    app_t *save = cur;
    int slot = app_alloc(AK_SA);
    if (slot < 0) { api->write("No window slots left\n"); return; }
    cur = &apps[slot];
    cur->owner = (int)(ed - &apps[0]);
    w_save = api->cde_win_create(40 + (slot * 12) % 40, 18, SA_CW, SA_CH,
                                 "Save As", 4);
    if (w_save < 0) { app_free(cur); cur = save; return; }
    api->cde_win_menubar(w_save, "File");
    api->cde_win_menu_item(w_save, 0, "&Save Here", M_SA_HERE,   0);
    api->cde_win_menu_item(w_save, 0, "&Up",        M_SA_UP,     0);
    api->cde_win_menu_item(w_save, 0, "",           0, CDE_MENU_SEP);
    api->cde_win_menu_item(w_save, 0, "&Cancel",    M_SA_CANCEL, 0);
    sa_list = api->cde_win_list(w_save, 4, 4, SA_CW - 8, 74, TAG_SA_LIST);
    sa_edit = api->cde_win_edit(w_save, 4, 82, SA_CW - 8, 14,
                                "untitled.txt", 40, TAG_SA_EDIT);
    if (ed->epath[0]) {
        /* re-saving an existing file: start in its directory */
        path_dir(sa_dir, ed->epath);
    } else {
        scpy(sa_dir, USER_HOME);
    }
    sa_load();
    api->cde_focus_widget(sa_edit);
    api->cde_redraw();
    cur = save;
}

void sa_close(void) {
    app_t *sa = sa_find();
    if (!sa) return;
    app_t *prev = cur;
    cur = sa;
    CE_API()->cde_win_close(cur->win);
    cur->win = -1;
    sa_list = -1;
    sa_edit = -1;
    app_free(sa);
    cur = (prev && prev != sa && prev->used) ? prev : &apps[0];
}
