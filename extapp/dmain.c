/*
 * dmain.c - the desktop shell proper: sessions, desktop icons, Start menu,
 * context menus, the event loop and program launching.
 *
 * This is the only file with ce_main().  Everything the user sees on the
 * background belongs here; the windows themselves live in their own modules
 * (dfm.c, dterm.c, dedit.c, dset.c) and only talk to this file through the
 * small interface in desktop.h.
 *
 * Launching a program (the interesting part):
 *   - a console .ce gets a Terminal window that owns it (dterm.c), because a
 *     program without a GUI has nowhere else to write;
 *   - a GUI .ce (one that calls cde_enter) gets a host window: the kernel
 *     gives it a private 320x200 surface (cde_guest_begin), the program runs
 *     as its own process so a crash cannot take the desktop with it, and
 *     whatever it draws shows up in the window, panning with the wheel.
 * The program kind is read from the .ce header, so no name list is involved.
 */
#include "desktop.h"

/* the kernel writes the system-call table pointer into this slot before
 * ce_main() runs; it must exist in exactly one of the shell's modules */
catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

app_t  apps[MAX_APP];
app_t *cur = &apps[0];
app_t *fm_app;
int    quit;

/* the guest host window while a GUI program runs inside a window */
static int guest_host = -1;

/* ---- sessions ------------------------------------------------------ */

int app_alloc(int kind) {
    for (int i = 0; i < MAX_APP; i++)
        if (!apps[i].used) {
            app_t *a = &apps[i];
            for (uint32_t k = 0; k < sizeof(app_t); k++) ((char *)a)[k] = 0;
            a->used = 1;
            a->kind = kind;
            a->list = -1;
            a->edit = -1;
            a->win = -1;
            a->owner = -1;
            return i;
        }
    return -1;
}

void app_free(app_t *a) {
    a->used = 0;
    a->kind = AK_NONE;
    a->win = -1;
    a->list = -1;
    a->edit = -1;
}

app_t *app_by_win(int win) {
    if (win < 0) return 0;
    for (int i = 0; i < MAX_APP; i++)
        if (apps[i].used && apps[i].win == win) return &apps[i];
    return 0;
}

static int id_in(const int *ids, int n, int wid) {
    for (int i = 0; i < n; i++) if (ids[i] == wid && wid > 0) return 1;
    return 0;
}

app_t *app_by_widget(int wid) {
    if (wid <= 0) return 0;
    for (int i = 0; i < MAX_APP; i++) {
        app_t *a = &apps[i];
        if (!a->used) continue;
        if (a->list == wid || a->edit == wid) return a;
        if (a->kind == AK_SET) {
            if (id_in(a->set_wall, 8, wid) || id_in(a->set_mouse, 3, wid) ||
                id_in(a->set_wheel, 4, wid) || id_in(a->set_fold, 3, wid) ||
                id_in(a->set_res, 2, wid))
                return a;
        }
    }
    return 0;
}

/* close everything still open (used on exit) */
void app_foreach_close(void) {
    for (int i = 0; i < MAX_APP; i++) {
        if (!apps[i].used) continue;
        cur = &apps[i];
        switch (apps[i].kind) {
        case AK_FM:   fm_close(); break;
        case AK_TERM: term_close(); break;
        case AK_ED:   ed_close(); break;
        case AK_SA:   sa_close(); break;
        case AK_RN:   rn_close(); break;
        case AK_SET:  set_close(); break;
        default: break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* launching programs                                                  */
/* ------------------------------------------------------------------ */

/* GUI program hosting: the window is a view onto the program's 320x200
 * surface, scaled to whatever size the window has.  The program runs as a
 * job, so the desktop is not stuck inside sys_shell() while it plays. */
#define GUEST_CW 318
#define GUEST_CH 167

static int guest_job;            /* job id of the hosted program (0 = none) */

static void guest_run(const char *path) {
    catos_api_t *api = CE_API();
    char title[32], cwd[PATH_MAX];
    const char *base = path;
    for (const char *q = path; *q; q++) if (*q == '/') base = q + 1;
    scpy(title, base);
    path_dir(cwd, path);

    int host = api->cde_guest_begin(GUEST_CW, GUEST_CH, title);
    if (host < 0) {
        char b[48];
        scpy(b, "program window failed: code ");
        app_uint(b, (unsigned)(-host));
        if (cur->win >= 0) term_put(b);
        return;
    }

    int job = job_start(cwd, path, "");
    if (job <= 0) {
        api->cde_guest_end();            /* also closes the empty host */
        term_open(cwd);
        if (cur->win >= 0) {
            char b[56];
            scpy(b, "Cannot start the program (");
            app_uint(b, (unsigned)(job < 0 ? -job : 0));
            scat(b, ")");
            term_put(b);
        }
        return;
    }

    guest_host = host;
    guest_job = job;
    api->cde_redraw();
}

/* While a hosted program runs, the desktop hand stays off the shared CDE
 * state: the guest owns the window table, the event queue and the drawing
 * surface.  All we do is notice when it is gone and put the desktop back. */
static void guest_pump(void) {
    if (guest_job <= 0) return;
    catos_api_t *api = CE_API();
    if (api->cde_job_state(guest_job) == 0) return;

    api->cde_job_close(guest_job);
    guest_job = 0;
    guest_host = -1;
    api->cde_guest_end();                /* reap guest windows + host */
    api->cde_redraw();
}

int run_ce_path(const char *path) {
    if (!path || !path[0]) return 0;
    int kind = file_kind(path);
    if (kind < 0) kind = is_ce(path) ? 0 : -1;
    if (kind < 0) return 0;
    if (kind == 0) { term_open_app(path); return 1; }
    guest_run(path);
    return 1;
}

/* ------------------------------------------------------------------ */
/* shell commands (Start menu + desktop icons)                         */
/* ------------------------------------------------------------------ */

/* ---- desktop icons from /etc/desktop.icons (Phase 21) ----------------
 * One line per icon:   label|program|kind
 *   program: @fm @term @editor @docs @settings, or a path like /bin/calc.ce
 *   kind:    0 computer, 1 terminal, 2 editor, 3 folder (default 3)
 * The kernel-side CDE only stores an integer tag per icon, so external
 * programs get ICON_PROG_BASE + index and the path lives in icon_progs[].
 * A missing file falls back to the four built-ins. */
#define ICON_PROG_BASE 1000
#define ICON_PROG_MAX  24
#define ICONS_PATH     "/etc/desktop.icons"
#define STARTMENU_PATH "/etc/startmenu"

static char icon_progs[ICON_PROG_MAX][72];
static int  icon_prog_n;

/* Register a program path/name from /etc/startmenu or /etc/desktop.icons;
 * returns the command tag to emit, or -1 when the table is full. */
static int prog_add(catos_api_t *api, const char *p) {
    if (!p || !*p) return -1;
    for (int i = 0; i < icon_prog_n; i++)
        if (api->strcmp(icon_progs[i], p) == 0) return ICON_PROG_BASE + i;
    if (icon_prog_n >= ICON_PROG_MAX) return -1;
    scpy_n(icon_progs[icon_prog_n], p, sizeof(icon_progs[0]));
    return ICON_PROG_BASE + icon_prog_n++;
}

/* Kinds are 1..5 (see cde.h): 1 computer, 2 folder, 3 terminal,
 * 4 editor, 5 generic app. */
static int icon_kind_from(const char *s) {
    int v = 0;
    if (!s) return CDE_ICON_FOLDER;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    if (v < CDE_ICON_COMPUTER || v > CDE_ICON_APP) v = CDE_ICON_FOLDER;
    return v;
}

static int builtin_tag(const char *p) {
    catos_api_t *api = CE_API();
    if (api->strcmp(p, "@fm") == 0)       return CMD_FM;
    if (api->strcmp(p, "@computer") == 0) return CMD_ROOT;
    if (api->strcmp(p, "@root") == 0)     return CMD_ROOT;
    if (api->strcmp(p, "@term") == 0)     return CMD_TERM;
    if (api->strcmp(p, "@editor") == 0)   return CMD_EDITOR;
    if (api->strcmp(p, "@docs") == 0)     return CMD_DOCS;
    if (api->strcmp(p, "@settings") == 0) return CMD_SETTINGS;
    if (api->strcmp(p, "@control") == 0)  return CMD_SETTINGS;
    if (api->strcmp(p, "@dev") == 0)      return CMD_DEV;
    if (api->strcmp(p, "@home") == 0)     return CMD_HOME;
    if (api->strcmp(p, "@pictures") == 0) return CMD_PICTURES;
    if (api->strcmp(p, "@music") == 0)    return CMD_MUSIC;
    if (api->strcmp(p, "@programs") == 0) return CMD_PROGRAMS;
    if (api->strcmp(p, "@help") == 0)     return CMD_HELP;
    if (api->strcmp(p, "@about") == 0)    return CMD_ABOUT;
    if (api->strcmp(p, "@shutdown") == 0) return CMD_SHUTDOWN;
    return -1;
}

#define DESK_DIR        "/home/user/Desktop"
#define ICON_FILE_BASE  2000
#define ICON_FILE_MAX   16
#define ICON_SLOTS      12          /* 3 columns x 4 rows in the 320x240 grid */

static char icon_files[ICON_FILE_MAX][PATH_MAX];
static int  icon_file_isdir[ICON_FILE_MAX];
static int  icon_file_n;

static struct {
    char label[64];
    int  kind;
    int  tag;
} icon_seeds[ICON_SLOTS];
static int icon_seed_n;

static void icon_seed_add(const char *label, int kind, int tag) {
    if (icon_seed_n >= ICON_SLOTS || !label || !*label) return;
    scpy_n(icon_seeds[icon_seed_n].label, label, 64);
    icon_seeds[icon_seed_n].kind = kind;
    icon_seeds[icon_seed_n].tag = tag;
    icon_seed_n++;
}

static void icons_load(catos_api_t *api) {
    static char b[512];
    icon_prog_n = 0;
    icon_file_n = 0;
    icon_seed_n = 0;

    int n = api->cat(ICONS_PATH, b, sizeof(b) - 1);
    int any = 0;
    if (n > 0) {
        b[n] = 0;
        char *p = b;
        while (*p) {
            char *e = p;
            while (*e && *e != '\n' && *e != '\r') e++;
            char sv = *e;
            *e = 0;
            if (*p && *p != '#') {
                char *label = p, *prog = 0, *kind = 0, *q = p;
                while (*q && *q != '|') q++;
                if (*q == '|') {
                    *q = 0;
                    prog = q + 1;
                    q = prog;
                    while (*q && *q != '|') q++;
                    if (*q == '|') { *q = 0; kind = q + 1; }
                }
                if (prog && *prog) {
                    int tag = builtin_tag(prog);
                    if (tag < 0) tag = prog_add(api, prog);
                    if (tag >= 0) {
                        icon_seed_add(label, icon_kind_from(kind), tag);
                        any = 1;
                    }
                }
            }
            *e = sv;
            if (sv == 0) break;
            p = e + 1;
        }
    }
    if (!any) {
        icon_seed_add("My Computer", CDE_ICON_COMPUTER, CMD_FM);
        icon_seed_add("Terminal",    CDE_ICON_TERMINAL, CMD_TERM);
        icon_seed_add("Editor",      CDE_ICON_EDITOR,   CMD_EDITOR);
        icon_seed_add("Documents",   CDE_ICON_FOLDER,   CMD_DOCS);
    }

    /* Desktop folder contents become icons as well.  Users drop files into
     * /home/user/Desktop (through My Computer or the shell); each one is an
     * icon whose tag encodes its index in icon_files[]. */
    static struct ls_buf dl;
    dl.n = 0;
    if (api->ls(DESK_DIR, ui_ls_cb, &dl) == 0) {
        ls_sort(&dl);
        for (int i = 0; i < dl.n && icon_seed_n < ICON_SLOTS; i++) {
            if (scmp(dl.name[i], "..") == 0 || scmp(dl.name[i], ".") == 0)
                continue;
            if (icon_file_n >= ICON_FILE_MAX) break;
            int idx = icon_file_n;
            path_join(icon_files[idx], DESK_DIR, dl.name[i]);
            icon_file_isdir[idx] = dl.dir[i];
            icon_file_n++;
            int kind = dl.dir[i] ? CDE_ICON_FOLDER
                       : (is_ce(dl.name[i]) ? CDE_ICON_APP : CDE_ICON_EDITOR);
            icon_seed_add(dl.name[i], kind, ICON_FILE_BASE + idx);
        }
    }

    /* 3 columns x 4 rows: cell 100 x 50; icon glyph x = 38 + col*100, y = 4 + row*50.
     * The icon glyph is 24 wide; label lines (max 11 chars = 88 px) centre on
     * the glyph centre so nothing overlaps the next column. */
    int col = 0, row = 0;
    for (int i = 0; i < icon_seed_n; i++) {
        if (col >= 3) break;
        api->cde_desk_icon(38 + col * 100, 4 + row * 50,
                           icon_seeds[i].kind, icon_seeds[i].label,
                           icon_seeds[i].tag);
        row++;
        if (row >= 4) { row = 0; col++; }
    }
}

/* ---- Start menu from the boot volume's /etc/startmenu (API 2.28) ---- */
static int eq_s(const char *a, const char *b) {
    if (!a || !b) return 0;
    while (*a && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static int start_icon_from(const char *s) {
    if (eq_s(s, "computer")) return CDE_START_ICON_COMPUTER;
    if (eq_s(s, "terminal")) return CDE_START_ICON_TERMINAL;
    if (eq_s(s, "editor"))   return CDE_START_ICON_EDITOR;
    if (eq_s(s, "folder"))   return CDE_START_ICON_FOLDER;
    if (eq_s(s, "settings")) return CDE_START_ICON_SETTINGS;
    if (eq_s(s, "calc"))     return CDE_START_ICON_CALC;
    if (eq_s(s, "info"))     return CDE_START_ICON_INFO;
    if (eq_s(s, "docs"))     return CDE_START_ICON_DOCS;
    if (eq_s(s, "pictures")) return CDE_START_ICON_PICTURES;
    if (eq_s(s, "music"))    return CDE_START_ICON_MUSIC;
    if (eq_s(s, "games"))    return CDE_START_ICON_GAMES;
    if (eq_s(s, "help"))     return CDE_START_ICON_HELP;
    if (eq_s(s, "control"))  return CDE_START_ICON_CONTROL;
    if (eq_s(s, "devices"))  return CDE_START_ICON_DEVICES;
    return CDE_START_ICON_APP;
}

/* Each line: side|label|program|icon   (side: left or right)
 * program: @builtin shortcut or a CE name/path resolved at launch time
 * with the shared cwd -> PATH -> /bin rule on the mounted boot volume. */
static void startmenu_load(catos_api_t *api) {
    api->cde_start_clear();
    api->cde_start_search("Search programs and files");
    char user[24];
    user[0] = 0;
    if (api->env_get) api->env_get("USER", user, (int)sizeof(user));
    api->cde_start_user(user[0] ? user : "user");

    char b[1024];
    int n = api->cat(STARTMENU_PATH, b, (int)sizeof(b) - 1);
    int left_n = 0, right_n = 0;
    if (n > 0) {
        b[n] = 0;
        char *p = b;
        while (*p) {
            char *e = p;
            while (*e && *e != '\n' && *e != '\r') e++;
            char sv = *e;
            *e = 0;
            if (*p && *p != '#' && *p != ';') {
                char *f[4] = { 0, 0, 0, 0 };
                int nf = 0;
                char *q = p;
                while (nf < 4) {
                    f[nf++] = q;
                    while (*q && *q != '|') q++;
                    if (*q == '|') { *q = 0; q++; }
                    else break;
                }
                if (nf >= 3 && f[1][0] && f[2][0]) {
                    int tag = builtin_tag(f[2]);
                    if (tag < 0) tag = prog_add(api, f[2]);
                    if (tag >= 0) {
                        int ik = start_icon_from(nf >= 4 ? f[3] : "app");
                        if (eq_s(f[0], "right")) {
                            if (api->cde_start_side_item(f[1], tag, ik, 0) >= 0)
                                right_n++;
                        } else {
                            if (api->cde_start_item_icon(f[1], tag, ik, 0) >= 0)
                                left_n++;
                        }
                    }
                }
            }
            *e = sv;
            if (sv == 0) break;
            p = e + 1;
        }
    }
    if (left_n + right_n == 0) {
        /* old volume without /etc/startmenu: Win7-style built-in defaults */
        api->cde_start_item_icon("My Computer", CMD_ROOT, CDE_START_ICON_COMPUTER, 0);
        api->cde_start_item_icon("Terminal", CMD_TERM, CDE_START_ICON_TERMINAL, 0);
        api->cde_start_item_icon("Editor", CMD_EDITOR, CDE_START_ICON_EDITOR, 0);
        api->cde_start_item_icon("Settings", CMD_SETTINGS, CDE_START_ICON_SETTINGS, 0);
        api->cde_start_side_item("Documents", CMD_DOCS, CDE_START_ICON_DOCS, 0);
        api->cde_start_side_item("Computer", CMD_ROOT, CDE_START_ICON_COMPUTER, 0);
        api->cde_start_side_item("Control Panel", CMD_SETTINGS, CDE_START_ICON_CONTROL, 0);
        api->cde_start_side_item("Help and Support", CMD_HELP, CDE_START_ICON_HELP, 0);
    }
    api->cde_start_programs("All programs", CMD_PROGRAMS);
    api->cde_start_shutdown("Shut down", CMD_SHUTDOWN);
}

/* ---- Taskbar launchers from /etc/taskbar/*.cl (API 2.29) ------------
 * Each .cl file is one pinned shortcut.  Format (one item per line):
 *     label|target|icon
 *   label:  text shown as the button tooltip (kept short, <= 20 chars)
 *   target: @builtin shortcut, or a .ce name/path (cwd -> PATH -> /bin)
 *   icon:   app / computer / terminal / editor / folder / settings / calc /
 *           info / docs / pictures / music / games / help / control / devices
 * Lines starting with '#' or ';' and blank lines are ignored.  Multiple
 * items may live in one .cl file, and files are loaded in sorted order. */
#define TASKBAR_DIR "/etc/taskbar"

static void taskbar_load(catos_api_t *api) {
    api->cde_taskbar_clear();
    static struct ls_buf tb;
    tb.n = 0;
    if (api->ls(TASKBAR_DIR, ui_ls_cb, &tb) != 0) return;
    ls_sort(&tb);
    char b[2048];
    for (int f = 0; f < tb.n; f++) {
        if (tb.dir[f]) continue;
        int nl = api->strlen(tb.name[f]);
        if (nl < 3) continue;
        /* only .cl files (case-insensitive) */
        const char *nm = tb.name[f];
        if (!(nm[nl-3]=='.' && (nm[nl-2]=='c'||nm[nl-2]=='C') &&
              (nm[nl-1]=='l'||nm[nl-1]=='L'))) continue;
        char path[160];
        path_join(path, TASKBAR_DIR, nm);
        int n = api->cat(path, b, (int)sizeof(b) - 1);
        if (n <= 0) continue;
        b[n] = 0;
        char *p = b;
        while (*p) {
            char *e = p;
            while (*e && *e != '\n' && *e != '\r') e++;
            char sv = *e;
            *e = 0;
            if (*p && *p != '#' && *p != ';') {
                char *lab = p, *tgt = 0, *ico = 0;
                char *q = p;
                while (*q && *q != '|') q++;
                if (*q == '|') { *q = 0; tgt = q + 1; }
                if (tgt) {
                    q = tgt;
                    while (*q && *q != '|') q++;
                    if (*q == '|') { *q = 0; ico = q + 1; }
                }
                if (tgt && *tgt) {
                    int tag = builtin_tag(tgt);
                    if (tag < 0) tag = prog_add(api, tgt);
                    if (tag >= 0) {
                        int ik = start_icon_from(ico ? ico : "app");
                        api->cde_taskbar_item(lab, tag, ik);
                    }
                }
            }
            *e = sv;
            if (sv == 0) break;
            p = e + 1;
        }
    }
}

static unsigned int dir_sig(catos_api_t *api, const char *path) {
    static struct ls_buf sl;
    sl.n = 0;
    if (api->ls(path, ui_ls_cb, &sl) != 0) return 0;
    ls_sort(&sl);
    unsigned int h = 2166136261u;
    for (int i = 0; i < sl.n; i++) {
        if (scmp(sl.name[i], "..") == 0 || scmp(sl.name[i], ".") == 0)
            continue;
        const char *p = sl.name[i];
        while (*p) { h = (h ^ (unsigned char)*p++) * 16777619u; }
        h = (h ^ (unsigned)(sl.dir[i] ? 0x55 : 0xAA)) * 16777619u;
    }
    return h;
}

static void shell_cmd(int tag) {
    /* Desktop file icon: open the file in the editor, run a .ce, or enter a
     * directory in My Computer. */
    if (tag >= ICON_FILE_BASE && tag < ICON_FILE_BASE + ICON_FILE_MAX) {
        int idx = tag - ICON_FILE_BASE;
        if (idx >= 0 && idx < icon_file_n) {
            if (icon_file_isdir[idx]) {
                fm_open_path(icon_files[idx]);
            } else if (!run_ce_path(icon_files[idx])) {
                ed_open(icon_files[idx]);
            }
        }
        return;
    }
    /* Desktop icon / Start menu entry pointing at a real program: resolve
     * on the mounted boot volume (cwd first, then PATH, then /bin) and launch
     * it through the normal console/GUI classification. */
    if (tag >= ICON_PROG_BASE) {
        catos_api_t *api = CE_API();
        int idx = tag - ICON_PROG_BASE;
        if (idx >= 0 && idx < icon_prog_n) {
            char rp[PATH_MAX];
            if (api->fs_which(icon_progs[idx], rp, (int)sizeof(rp)) == 0)
                run_ce_path(rp);
        }
        return;
    }
    switch (tag) {
    case CMD_FM:       fm_open_path(USER_HOME); break;
    case CMD_ROOT:     fm_open_path("/"); break;
    case CMD_TERM:     term_open(USER_HOME); break;
    case CMD_EDITOR:   ed_open(""); break;
    case CMD_DOCS:     fm_open_path("/home/user/Documents"); break;
    case CMD_PICTURES: fm_open_path("/home/user/Pictures"); break;
    case CMD_MUSIC:    fm_open_path("/home/user/Music"); break;
    case CMD_PROGRAMS: fm_open_path("/bin"); break;
    case CMD_HOME:     fm_open_path(USER_HOME); break;
    case CMD_DEV:      fm_open_path("/dev"); break;
    case CMD_SETTINGS: set_open(); break;
    case CMD_HELP:
    case CMD_ABOUT: {
        term_open(USER_HOME);
        /* term_open() leaves cur where it was, so look the window up */
        app_t *t = 0;
        for (int i = 0; i < MAX_APP; i++)
            if (apps[i].used && apps[i].kind == AK_TERM) { t = &apps[i]; break; }
        if (t) {
            app_t *keep = cur;
            cur = t;
            if (tag == CMD_HELP) {
                term_put("CatOS quick help");
                term_put("Double-click icons or use Start.");
                term_put("Terminal: type help for shell commands.");
                term_put("Program lookup: cwd .ce -> PATH -> /bin");
            } else {
                term_put("CatOS 0.17 / CDE 0.17 / desktop 0.17");
                term_put("file manager + rename + menus,");
                term_put("program windows for GUI apps");
                char vol[24];
                vol[0] = 0;
                if (CE_API()->fs_volume_name) CE_API()->fs_volume_name(vol, sizeof(vol));
                if (vol[0]) {
                    term_put("boot volume: ");
                    term_put(vol);
                }
                term_put("boot medium: ");
                {
                    int bm = CE_API()->boot_medium ? CE_API()->boot_medium() : 0;
                    term_put(bm == 2 ? "cd-rom (live RAM disk)"
                             : bm == 1 ? "hard disk" : "unknown");
                }
            }
            cur = keep;
        }
        break;
    }
    case CMD_SHUTDOWN:
        /* ACPI S5.  FAT is synced by the kernel before the power is cut,
         * so a running terminal command cannot leave a torn directory. */
        CE_API()->poweroff();
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ */
/* context menus                                                       */
/* ------------------------------------------------------------------ */

static app_t *ctx_owner;          /* session that opened the popup */

static void desktop_menu(int x, int y) {
    if (!menu_open(x, y)) return;
    menu_item("My &Computer", CTX_D_FM);
    menu_item("&Terminal",    CTX_D_TERM);
    menu_item("&Editor",      CTX_D_EDITOR);
    menu_sep();
    menu_item("&Settings...", CTX_D_SET);
    menu_item("&Home folder", CTX_D_HOME);
    menu_item("Open &Desktop folder", CTX_D_DESK);
    menu_item("&Refresh Desktop", CTX_D_REFRESH);
    menu_sep();
    menu_item("Shut &Down...", CTX_D_SHUT);
    menu_show();
}

static void ctx_dispatch(int tag) {
    app_t *keep = cur;
    if (ctx_owner && ctx_owner->used) cur = ctx_owner;
    switch (tag) {
    /* desktop */
    case CTX_D_FM:     fm_open_path(USER_HOME); break;
    case CTX_D_TERM:   term_open(USER_HOME); break;
    case CTX_D_EDITOR: ed_open(""); break;
    case CTX_D_SET:    set_open(); break;
    case CTX_D_HOME:   fm_open_path(USER_HOME); break;
    case CTX_D_DESK:   fm_open_path(DESK_DIR); break;
    case CTX_D_REFRESH:
        CE_API()->cde_desk_clear();
        icons_load(CE_API());
        CE_API()->cde_redraw();
        break;
    case CTX_D_SHUT:   CE_API()->poweroff(); break;
    /* file manager */
    case CTX_FM_OPEN:
        if (cur->kind == AK_FM && fm_selected() >= 0) fm_open_row(cur->sel);
        break;
    case CTX_FM_RUN:
        if (cur->kind == AK_FM && fm_selected() >= 0) {
            char np[PATH_MAX];
            path_join(np, cur->path, cur->raw[cur->sel]);
            run_ce_path(np);
        }
        break;
    case CTX_FM_EDIT:
        if (cur->kind == AK_FM && fm_selected() >= 0) {
            char np[PATH_MAX];
            path_join(np, cur->path, cur->raw[cur->sel]);
            ed_open(np);
        }
        break;
    case CTX_FM_REN:     rn_open(); break;
    case CTX_FM_DEL:     fm_delete(); break;
    case CTX_FM_NEWDIR:  fm_new_dir(); break;
    case CTX_FM_NEWFILE: fm_new_file(); break;
    case CTX_FM_REFRESH: if (cur->kind == AK_FM) fm_load(cur->path); break;
    case CTX_FM_UP:      fm_up(); break;
    case CTX_FM_HOME:    fm_load(USER_HOME); break;
    default: break;
    }
    if (keep && keep->used) cur = keep;
    ctx_owner = 0;
}

/* right click: the core reports window/widget/icon under the pointer and the
 * shell decides which menu belongs there */
static void on_rclick(cde_event_t *ev) {
    app_t *a = app_by_win(ev->tag);
    ctx_owner = a;
    if (!a) {
        desktop_menu(ev->x, ev->y);      /* bare desktop */
        return;
    }
    cur = a;
    if (a->kind == AK_FM) {
        int row = (ev->widget == a->list) ? ev->key : -1;
        if (row >= 0) fm_select(row);
        fm_context_menu(row, ev->x, ev->y);
        return;
    }
    if (a->kind == AK_TERM) {
        if (!menu_open(ev->x, ev->y)) return;
        menu_item("&Clear",    M_TERM_CLEAR);
        menu_item("&Commands", M_TERM_HELP);
        menu_sep();
        menu_item("&Close",    M_TERM_CLOSE);
        menu_show();
        return;
    }
    if (a->kind == AK_ED) {
        if (!menu_open(ev->x, ev->y)) return;
        menu_item("&Save",       M_ED_SAVE);
        menu_item("Save &As...", M_ED_SAVEAS);
        menu_sep();
        menu_item("&Close",      M_ED_CLOSE);
        menu_show();
        return;
    }
}

/* ------------------------------------------------------------------ */
/* window menus / closes                                               */
/* ------------------------------------------------------------------ */

static void win_menu(cde_event_t *ev) {
    app_t *a = app_by_win(ev->widget);
    if (!a) return;
    cur = a;
    switch (a->kind) {
    case AK_FM:   fm_menu(ev->tag); break;
    case AK_TERM: term_menu(ev->tag); break;
    case AK_ED:   ed_menu(ev->tag); break;
    case AK_SET:  set_menu(ev->tag); break;
    case AK_SA:
        if (ev->tag == M_SA_HERE) sa_confirm();
        else if (ev->tag == M_SA_UP) { path_up(a->path); sa_refresh(); }
        else if (ev->tag == M_SA_CANCEL) sa_close();
        break;
    case AK_RN:
        if (ev->tag == M_RN_OK) rn_confirm();
        else if (ev->tag == M_RN_CANCEL) rn_close();
        break;
    default: break;
    }
}

static void on_win_close(int id) {
    /* the host window of a running guest: closing it would hide the program
     * while it keeps drawing; the window goes away with cde_guest_end() */
    if (guest_host >= 0 && id == guest_host) return;
    app_t *a = app_by_win(id);
    if (!a) { CE_API()->cde_win_close(id); return; }
    app_t *saved = cur;
    cur = a;
    switch (a->kind) {
    case AK_FM:   fm_close(); break;
    case AK_TERM: term_close(); break;
    case AK_ED:   ed_close(); break;
    case AK_SA:   sa_close(); break;
    case AK_RN:   rn_close(); break;
    case AK_SET:  set_close(); break;
    default:      CE_API()->cde_win_close(id); app_free(a); break;
    }
    if (cur == a || !cur->used) cur = &apps[0];
    if (saved && saved->used && saved != a) cur = saved;
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    (void)argc; (void)argv;

    if (!api->cde_enter("CatOS 0.17")) return 1;

    cfg_load();
    cfg_apply();

    /* make sure the user Desktop folder exists (silently ignore EEXIST) */
    api->mkdir(DESK_DIR);

    icons_load(api);
    {
        unsigned int sig0 = dir_sig(api, DESK_DIR);
        unsigned int poll_at = api->ticks();
        (void)sig0; (void)poll_at;
    }

    api->cde_start_button("Start");
    startmenu_load(api);
    taskbar_load(api);

    api->cde_redraw();

    quit = 0;
    while (!quit) {
        /* A hosted program owns the shared CDE state while it runs (window
         * table, event queue, drawing surface).  Touching any of it from
         * here would race with the guest process, so just wait for it. */
        if (guest_job > 0) {
            /* Keep polling for the guest's exit, but stay off the shared CDE
             * state while its window is highlighted -- the guest process owns
             * the window table and widgets in that frame.  As soon as another
             * window is highlighted the desktop takes over again. */
            guest_pump();
            if (guest_job > 0 && api->cde_guest_owns_input()) {
                api->delay(10);
                continue;
            }
        }

        /* Programs and shell commands run as background jobs; their output
         * and exit codes are collected here, between events. */
        term_pump();

        /* Drop a file into /home/user/Desktop and it appears without a
         * restart: poll the directory signature about every 2 seconds. */
        {
            static unsigned int sig_last;
            static unsigned int sig_at;
            static int sig_init;
            unsigned int nowt = api->ticks();
            if (!sig_init) { sig_last = dir_sig(api, DESK_DIR); sig_at = nowt; sig_init = 1; }
            else if ((unsigned int)(nowt - sig_at) >= 200) {
                sig_at = nowt;
                unsigned int sg = dir_sig(api, DESK_DIR);
                if (sg != sig_last) {
                    sig_last = sg;
                    api->cde_desk_clear();
                    icons_load(api);
                    api->cde_redraw();
                }
            }
        }

        /* Drop/remove a .cl into /etc/taskbar and the launcher strip updates
         * within ~2 s, no reboot needed. */
        {
            static unsigned int tb_sig_last, tb_sig_at;
            static int tb_sig_init;
            unsigned int nowt = api->ticks();
            if (!tb_sig_init) {
                tb_sig_last = dir_sig(api, TASKBAR_DIR);
                tb_sig_at = nowt;
                tb_sig_init = 1;
            } else if ((unsigned int)(nowt - tb_sig_at) >= 200) {
                tb_sig_at = nowt;
                unsigned int sg = dir_sig(api, TASKBAR_DIR);
                if (sg != tb_sig_last) {
                    tb_sig_last = sg;
                    taskbar_load(api);
                    api->cde_redraw();
                }
            }
        }

        cde_event_t ev;
        int had_event = 0;
        while (api->cde_poll_event(&ev)) {
            had_event = 1;
            app_t *saved = cur;
            switch (ev.type) {
            case CDE_EVT_MENU:
                if (ev.tag >= 500) {
                    /* window menu-bar item, or a context menu that reused a
                     * window tag (the popup reports widget = -1) */
                    if (ev.widget < 0 && ctx_owner && ctx_owner->used)
                        ev.widget = ctx_owner->win;
                    win_menu(&ev);
                } else if (ev.tag >= 300) {
                    ctx_dispatch(ev.tag);
                } else {
                    shell_cmd(ev.tag);
                }
                break;

            case CDE_EVT_ICON_OPEN:
                shell_cmd(ev.tag);
                break;

            case CDE_EVT_RCLICK:
                on_rclick(&ev);
                break;

            case CDE_EVT_POPUP_CLOSE:
                /* the core closed the popup for us; nothing to undo */
                ctx_owner = 0;
                break;

            case CDE_EVT_LIST_SELECT: {
                app_t *a = app_by_widget(ev.widget);
                if (!a) break;
                cur = a;
                if (a->kind == AK_FM && ev.widget == a->list) {
                    cur->sel = ev.index;
                    unsigned now = api->ticks();
                    if (ev.index == cur->last_sel &&
                        (now - cur->last_tick) < 50) {
                        fm_open_row(ev.index);          /* double click */
                    } else {
                        cur->last_sel = ev.index;
                        cur->last_tick = now;
                    }
                } else if (a->kind == AK_SA && ev.widget == a->list) {
                    unsigned now = api->ticks();
                    if (ev.index == cur->last_sel &&
                        (now - cur->last_tick) < 50) {
                        sa_enter(ev.index);
                    } else {
                        cur->last_sel = ev.index;
                        cur->last_tick = now;
                    }
                }
                break;
            }

            case CDE_EVT_EDIT_SUBMIT: {
                app_t *a = app_by_widget(ev.widget);
                if (!a) break;
                cur = a;
                if (a->kind == AK_TERM && ev.widget == a->edit) term_submit();
                else if (a->kind == AK_SA && ev.widget == a->edit) sa_confirm();
                else if (a->kind == AK_RN && ev.widget == a->edit) rn_confirm();
                break;
            }

            case CDE_EVT_CLICK: {
                app_t *a = app_by_widget(ev.widget);
                if (a && a->kind == AK_SET) { cur = a; set_click(a, ev.tag); }
                break;
            }

            case CDE_EVT_WIN_CLOSE:
                on_win_close(ev.widget);
                break;

            case CDE_EVT_WIN_RESIZED: {
                app_t *a = app_by_win(ev.widget);
                if (a && a->kind == AK_ED) { cur = a; ed_resize(ev.index, ev.key); }
                break;
            }

            case CDE_EVT_WHEEL: {
                /* the guest picture is scaled to fit now, so there is nothing
                 * left to pan: the wheel belongs to the guest program */
                app_t *a = app_by_win(ev.tag);
                if (a && a->kind == AK_ED) { cur = a; ed_wheel(ev.key); }
                break;
            }

            case CDE_EVT_KEY: {
                int fw = api->cde_focused_win();
                app_t *a = app_by_win(fw);
                if (a) cur = a;
                if (cur->kind == AK_TERM && cur->win >= 0 &&
                    fw == cur->win && cur->edit >= 0) {
                    if (ev.key == 0x100 || ev.key == 0x101) {   /* Up / Down */
                        term_history(ev.key == 0x100 ? -1 : 1);
                        break;
                    }
                    if (ev.key == 0x01 || ev.key == 0x15) {     /* ^A / ^U */
                        api->cde_set_text(cur->edit, "");
                        api->cde_redraw();
                        break;
                    }
                }
                if (cur->kind == AK_ED) ed_key(ev.key);
                break;
            }

            case CDE_EVT_QUIT:
                quit = 1;
                break;

            default:
                break;
            }
            if (quit) break;
            /* restore the previous session unless the handler freed it */
            if (saved && saved->used && cur != saved) cur = saved;
        }
        /* Idle: sleep a tick instead of spinning, which also gives the
         * scheduler a slot for the jobs we just polled. */
        if (!had_event) api->delay(8);
    }

    app_foreach_close();
    api->cde_exit();
    return 0;
}
