/*
 * dterm.c - the desktop Terminal: a window that behaves like the real shell.
 *
 * Two kinds of commands meet here:
 *   - a handful of GUI-native ones (ls, cd, cat, mkdir, rm, cp, df ...) that
 *     print straight into the window;
 *   - everything else, forwarded to the actual kernel shell through
 *     sys_shell(), whose console output is captured and wrapped into the
 *     window.  That is why ps / ping / kill / format / mount and bare
 *     program names behave exactly as they do at the text console.
 *
 * It is also how console programs get a face: double-clicking a .ce in the
 * file manager opens one of these windows and runs the program in it, which
 * is what "a terminal window per program" means here -- not cmd.exe, just a
 * window that owns the program's stdin/stdout.
 */
#include "desktop.h"

/* ---- session shorthand --------------------------------------------- */
#define w_term        (cur->win)
#define term_buf      (cur->tbuf)
#define term_ptrs     (cur->tptrs)
#define term_n        (cur->tn)
#define term_list     (cur->list)
#define term_edit     (cur->edit)
#define term_cwd      (cur->tcwd)
#define term_hist     (cur->thist)
#define term_hist_n   (cur->thist_n)
#define term_hist_pos (cur->thist_pos)

int term_edit_tag(void) { return TAG_TERM_EDIT; }

/* ------------------------------------------------------------------ */
/* output                                                              */
/* ------------------------------------------------------------------ */

void term_refresh(void) {
    if (term_list < 0) return;
    for (int i = 0; i < term_n; i++) term_ptrs[i] = term_buf[i];
    CE_API()->cde_list_items(term_list, term_ptrs, term_n);
    CE_API()->cde_list_scroll(term_list, TERM_MAX);
}

static void term_put_row(const char *s) {
    if (term_n < TERM_MAX) {
        scpy_n(term_buf[term_n], s, TERM_COLS + 1);
        term_n++;
    } else {
        for (int i = 1; i < TERM_MAX; i++) scpy(term_buf[i - 1], term_buf[i]);
        scpy_n(term_buf[TERM_MAX - 1], s, TERM_COLS + 1);
    }
}

/* Wrap at the last space inside the window: a 34-column list cannot show an
 * 80-column ps row, but it can show all of it across two rows, which beats
 * silently truncating real output. */
void term_put(const char *s) {
    if (!s) return;
    int n = slen(s);
    if (n <= TERM_COLS) { term_put_row(s); term_refresh(); return; }
    char row[TERM_COLS + 1];
    int i = 0;
    while (i < n) {
        int take = n - i;
        if (take > TERM_COLS) take = TERM_COLS;
        if (take == TERM_COLS && i + take < n) {
            int sp = -1;
            for (int k = take - 1; k > take / 2; k--)
                if (s[i + k] == ' ') { sp = k; break; }
            if (sp > 0) take = sp;
        }
        scpy_n(row, s + i, take + 1);
        term_put_row(row);
        i += take;
        while (i < n && s[i] == ' ') i++;
    }
    term_refresh();
}

static void term_cwd_status(void) {
    if (w_term < 0) return;
    char p[40];
    scpy(p, "catos:");
    scat(p, term_cwd);
    scat(p, "$ ");
    if (term_edit >= 0) CE_API()->cde_set_prompt(term_edit, p);
    char b[64];
    scpy(b, "catos:");
    scat(b, term_cwd);
    CE_API()->cde_win_status(w_term, b);
}

void term_clear(void) {
    term_n = 0;
    term_refresh();
}

/* ------------------------------------------------------------------ */
/* paths / small commands                                              */
/* ------------------------------------------------------------------ */

/* resolve a terminal argument against term_cwd; '~' means USER_HOME */
static void term_resolve(const char *arg, char *out) {
    char t[PATH_MAX + 32];
    if (!arg || !arg[0]) scpy_n(t, term_cwd, sizeof(t));
    else if (arg[0] == '~') {
        scpy(t, USER_HOME);
        if (arg[1] == '/') scat(t, arg + 1);
    } else if (arg[0] == '/') scpy_n(t, arg, sizeof(t));
    else {
        scpy_n(t, term_cwd, sizeof(t));
        if (slen(t) > 1) scat(t, "/");
        scat(t, arg);
    }
    path_clean(t);
    scpy_n(out, t, PATH_MAX);
}

/* Resolve NAME to a CE program: current directory first, then /bin.  A name
 * typed without the extension gets ".ce" appended.  This is what lets the
 * user type "/bin/gfxdemo.ce" (or just "snake") in the desktop terminal:
 * a GUI program opens in its own window with the picture scaled to fit,
 * a console program runs as a job like any other command. */
static int term_ce_path(const char *name, char *out) {
    catos_api_t *api = CE_API();
    char p[PATH_MAX + 8];
    int n = slen(name);
    int ext = n > 3 && name[n - 3] == '.' &&
              (name[n - 2] | 0x20) == 'c' && (name[n - 1] | 0x20) == 'e';
    term_resolve(name, out);
    if (api->file_exists(out) && file_kind(out) >= 0) return 1;
    if (ext) return 0;
    scpy_n(p, name, PATH_MAX);
    scat(p, ".ce");
    term_resolve(p, out);
    if (api->file_exists(out) && file_kind(out) >= 0) return 1;
    scpy_n(p, "/bin/", sizeof(p));
    scat(p, name);
    scat(p, ".ce");
    scpy_n(out, p, PATH_MAX);
    return api->file_exists(out) && file_kind(out) >= 0;
}

static void term_ls(const char *path) {
    struct ls_buf b;
    b.n = 0;
    if (CE_API()->ls(path, ui_ls_cb, &b) != 0) {
        term_put("ls: cannot open directory");
        return;
    }
    if (b.n == 0) { term_put("(empty directory)"); return; }
    ls_sort(&b);
    char line[TERM_COLS + 1];
    line[0] = 0;
    for (int i = 0; i < b.n; i++) {
        int need = slen(b.name[i]) + (b.dir[i] ? 1 : 0) + 1;
        if (slen(line) + need > TERM_COLS) { term_put(line); line[0] = 0; }
        scat(line, b.name[i]);
        if (b.dir[i]) scat(line, "/");
        if (i + 1 < b.n) scat(line, " ");
    }
    if (line[0]) term_put(line);
}

static void term_cat(const char *path) {
    char buf[2048];
    int n = CE_API()->cat(path, buf, (int)sizeof(buf));
    if (n < 0) { term_put("cat: cannot read file"); return; }
    if (n == 0) return;                      /* /dev/null or an empty file */
    char line[TERM_COLS + 1];
    int ln = 0, shown = 0;
    line[0] = 0;
    for (int i = 0; i < n; i++) {
        char c = buf[i];
        if (c == '\r') continue;
        if (c == '\n') {
            term_put(line);
            line[0] = 0; ln = 0;
            if (++shown >= 20) { term_put("... (truncated)"); return; }
            continue;
        }
        if (c < 32 || c >= 127) c = '.';     /* /dev/zero, binary files */
        if (ln < TERM_COLS) { line[ln++] = c; line[ln] = 0; }
    }
    if (line[0]) term_put(line);
}

static void term_write_redirect(const char *text, const char *arg, int append) {
    catos_api_t *api = CE_API();
    char np[PATH_MAX], buf[2048];
    term_resolve(arg, np);
    buf[0] = 0;
    if (append) {
        int old = api->cat(np, buf, (int)sizeof(buf) - 1);
        if (old > 0) buf[old] = 0; else buf[0] = 0;
    }
    scat(buf, text);
    scat(buf, "\n");
    int rc = api->save(np, buf, (unsigned)slen(buf));
    if (rc == 0) {
        char b[64];
        scpy(b, "wrote ");
        app_uint(b, (unsigned)slen(buf));
        scat(b, " bytes to ");
        scat(b, np);
        term_put(b);
    } else term_put("echo: write failed");
}

static void term_cd(const char *arg) {
    char np[PATH_MAX];
    term_resolve(arg, np);
    struct ls_buf b;
    b.n = 0;
    if (CE_API()->ls(np, ui_ls_cb, &b) != 0) {
        term_put("cd: no such directory");
        return;
    }
    scpy_n(term_cwd, np, sizeof(term_cwd));
    term_cwd_status();
}

/* ------------------------------------------------------------------ */
/* history                                                             */
/* ------------------------------------------------------------------ */

void term_history(int dir) {
    catos_api_t *api = CE_API();
    if (term_edit < 0 || term_hist_n == 0) return;
    if (dir < 0) { if (term_hist_pos > 0) term_hist_pos--; }
    else         { if (term_hist_pos < term_hist_n) term_hist_pos++; }
    const char *h = (term_hist_pos < term_hist_n) ? term_hist[term_hist_pos] : "";
    api->cde_set_text(term_edit, h);
    api->cde_redraw();
}

static void term_remember(const char *cmd) {
    if (!cmd || !cmd[0]) return;
    if (term_hist_n > 0 && scmp(term_hist[term_hist_n - 1], cmd) == 0) {
        term_hist_pos = term_hist_n;
        return;                          /* no duplicate consecutive entries */
    }
    if (term_hist_n == HIST_MAX) {
        for (int i = 1; i < HIST_MAX; i++) scpy(term_hist[i - 1], term_hist[i]);
        term_hist_n--;
    }
    scpy_n(term_hist[term_hist_n], cmd, 96);
    term_hist_n++;
    term_hist_pos = term_hist_n;
}

void term_help(void) {
    term_put("CatOS cmd - real shell, wrapped output");
    term_put("Files  ls dir cd pwd cat type more");
    term_put(" mkdir md touch rm del rmdir rd");
    term_put(" cp copy mv move ren stat tree find df");
    term_put(" echo write  > FILE  >> FILE");
    term_put("Apps   run FILE.ce [args]");
    term_put(" edit FILE  (opens GUI Editor)");
    term_put(" NAME [args] = /bin/NAME.ce");
    term_put("System reboot shutdown poweroff logoff exit cls");
    term_put("Shell  ps kill mem color mount disk");
    term_put(" ping curl dns ifconfig nettest");
    term_put(" format uname date ver help ?");
    term_put("Keys   Up/Down history  ^A clear");
}

/* ------------------------------------------------------------------ */
/* output of a background job                                          */
/* ------------------------------------------------------------------ */

/* One chunk of program output.  Reads arrive on arbitrary boundaries, so a
 * half line is kept in the session until its newline shows up; otherwise a
 * 200-byte read would cut rows in the middle. */
static void term_feed(app_t *a, const char *s, int n) {
    for (int i = 0; i < n; i++) {
        char c = s[i];
        if (c == '\r') continue;
        if (c == '\n') {
            a->jrow[a->jrow_n] = 0;
            term_put(a->jrow);
            a->jrow_n = 0;
            continue;
        }
        if (c < 32 || c >= 127) c = '.';     /* binary / control noise */
        if (a->jrow_n >= (int)sizeof(a->jrow) - 1) {
            a->jrow[a->jrow_n] = 0;
            term_put(a->jrow);
            a->jrow_n = 0;
        }
        a->jrow[a->jrow_n++] = c;
    }
}

static void term_flush_row(app_t *a) {
    if (a->jrow_n) {
        a->jrow[a->jrow_n] = 0;
        term_put(a->jrow);
        a->jrow_n = 0;
    }
}

/* Called from the event loop: copy whatever the jobs produced since the last
 * pass into their windows, and report the exit status of finished ones.
 * Nothing here blocks -- the programs run in their own processes. */
void term_pump(void) {
    static char buf[512];
    for (int i = 0; i < MAX_APP; i++) {
        app_t *a = &apps[i];
        if (!a->used || a->kind != AK_TERM || a->job <= 0) continue;

        app_t *save = cur;
        cur = a;

        int n, guard = 0;
        while (guard++ < 32 && (n = job_read(a->job, buf, (int)sizeof(buf))) > 0)
            term_feed(a, buf, n);

        int st = job_state(a->job);
        if (st == 1) {
            term_flush_row(a);
            int code = job_exit(a->job);
            job_close(a->job);
            a->job = 0;
            a->job_stdin = 0;
            char b[40];
            scpy(b, "[exit code: ");
            app_uint(b, (unsigned)code);
            scat(b, "]");
            term_put(b);
            term_cwd_status();
        } else if (st < 0) {
            term_flush_row(a);
            a->job = 0;
            a->job_stdin = 0;
            term_put("[job lost]");
        }
        cur = save;
    }
}

int term_job_running(void) {
    return (cur->kind == AK_TERM && cur->job > 0) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* running a program in this window                                    */
/* ------------------------------------------------------------------ */

/* Start a .ce program and let term_pump() collect its output.  The old code
 * called sys_shell("run PATH"), which waited for the program on this very
 * stack: the desktop stopped compositing, the mouse stopped answering and an
 * interactive program (calc) never got a keystroke.  A job fixes all three:
 * the program has its own process, its stdout lands in the job pipe and the
 * lines the user types go to its stdin. */
void term_run_line(const char *cmd, const char *cwd) {
    if (!cmd || !cmd[0]) return;

    /* A GUI program must not run inside this terminal: it would call
     * cde_enter() with no host surface and take the whole screen away from
     * the desktop.  Give it a program window instead (dmain.c does that). */
    if (file_kind(cmd) == 1 && run_ce_path(cmd)) return;

    if (cur->job > 0) {
        term_put("A program is still running.");
        return;
    }
    int job = job_start(cwd, cmd, "");
    if (job <= 0) {
        char b[56];
        scpy(b, "cannot start (error ");
        app_uint(b, (unsigned)(job < 0 ? -job : 0));
        scat(b, ")");
        term_put(b);
        return;
    }
    cur->job = job;
    cur->job_stdin = 1;
    cur->jrow_n = 0;
}

/* Anything that is not a built-in goes through /bin/sh.ce, which runs the
 * real shell in its own process and copies the captured console output into
 * the same kind of pipe.  ps / ping / format / df / mount therefore behave
 * exactly like they do at the text console, without freezing the desktop. */
static void term_shell(const char *line) {
    if (cur->job > 0) {
        term_put("A command is still running.");
        return;
    }
    int job = job_shell(term_cwd, line);
    if (job <= 0) {
        char b[56];
        scpy(b, "shell: cannot start (");
        app_uint(b, (unsigned)(job < 0 ? -job : 0));
        scat(b, ")");
        term_put(b);
        return;
    }
    cur->job = job;
    cur->job_stdin = 0;
    cur->jrow_n = 0;
}

/* ------------------------------------------------------------------ */
/* command dispatch                                                    */
/* ------------------------------------------------------------------ */

static void term_dispatch(char *cmdline) {
    catos_api_t *api = CE_API();
    char buf[96], np[PATH_MAX], dp[PATH_MAX];
    scpy_n(buf, cmdline, sizeof(buf));
    char *w[8];
    int n = split_words(buf, w, 8);
    if (n == 0) return;

    /* reboot / shutdown: real machine actions, not console tricks */
    if (scmp(w[0], "reboot") == 0 || scmp(w[0], "restart") == 0) {
        term_put("Rebooting...");
        api->reboot();
        return;                       /* never returns on real hardware */
    }
    if (scmp(w[0], "shutdown") == 0 || scmp(w[0], "poweroff") == 0) {
        term_put("Shutting down...");
        api->poweroff();              /* ACPI S5; never returns */
        return;
    }
    if (scmp(w[0], "logoff") == 0) {  /* leave CDE, back to the text shell */
        quit = 1;
        return;
    }
    /* "edit FILE" opens the desktop's GUI Editor (the text-mode editor would
     * block on kb_getkey and is not available from a window). */
    if (scmp(w[0], "edit") == 0 || scmp(w[0], "notepad") == 0) {
        char ep[PATH_MAX];
        term_resolve(n > 1 ? w[1] : 0, ep);
        ed_open(n > 1 ? ep : "");
        return;
    }
    /* `run FILE.ce` goes through the same helper a double-click uses, so a
     * GUI program opens in its own window instead of being refused by the
     * shell (which cannot host a second desktop). */
    if (scmp(w[0], "run") == 0 && n == 2) {
        char rp[PATH_MAX];
        term_resolve(w[1], rp);
        if (!api->file_exists(rp)) {
            char b[PATH_MAX];
            path_join(b, "/bin", w[1]);
            if (api->file_exists(b)) scpy(rp, b);
        }
        if (api->file_exists(rp)) { term_run_line(rp, term_cwd); return; }
        term_put("run: no such program");
        return;
    }
    /* "desktop" would recursively start another CDE on top of this one */
    if (scmp(w[0], "desktop") == 0) {
        term_put("desktop: already running");
        return;
    }
    if (scmp(w[0], "help") == 0 || scmp(w[0], "?") == 0) { term_help(); return; }
    if (scmp(w[0], "clear") == 0 || scmp(w[0], "cls") == 0) { term_clear(); return; }
    if (scmp(w[0], "exit") == 0 || scmp(w[0], "quit") == 0) {
        app_t *a = cur;
        if (a->win >= 0) {
            api->cde_win_close(a->win);
            a->win = -1; a->list = -1; a->edit = -1;
            app_free(a);
            cur = &apps[0];
        }
        return;
    }
    if (scmp(w[0], "pwd") == 0) { term_put(term_cwd); return; }
    if (scmp(w[0], "whoami") == 0) { term_put("user"); return; }
    if (scmp(w[0], "hostname") == 0) { term_cat("/dev/hostname"); return; }
    if (scmp(w[0], "ver") == 0 || scmp(w[0], "uname") == 0 ||
        scmp(w[0], "about") == 0) {
        term_cat("/dev/version");
        return;
    }
    if (scmp(w[0], "uptime") == 0 || scmp(w[0], "meminfo") == 0 ||
        scmp(w[0], "free") == 0) {
        char p[24];
        scpy(p, "/dev/");
        scat(p, scmp(w[0], "free") == 0 ? "meminfo" : w[0]);
        term_cat(p);
        return;
    }
    if (scmp(w[0], "date") == 0) {
        char t[24];
        api->time_str(t);
        term_put(t);
        return;
    }
    if (scmp(w[0], "ls") == 0 || scmp(w[0], "dir") == 0) {
        term_resolve(n > 1 ? w[1] : 0, np);
        term_ls(np);
        return;
    }
    if (scmp(w[0], "dev") == 0) { term_ls("/dev"); return; }
    if (scmp(w[0], "cd") == 0) { term_cd(n > 1 ? w[1] : USER_HOME); return; }
    if (scmp(w[0], "cat") == 0 || scmp(w[0], "type") == 0 ||
        scmp(w[0], "more") == 0) {
        if (n < 2) { term_put("cat: usage cat FILE"); return; }
        term_resolve(w[1], np);
        term_cat(np);
        return;
    }
    if (scmp(w[0], "mkdir") == 0 || scmp(w[0], "md") == 0) {
        if (n < 2) { term_put("mkdir: usage mkdir DIR"); return; }
        term_resolve(w[1], np);
        term_put(api->mkdir(np) == 0 ? "folder created" : "mkdir failed");
        return;
    }
    if (scmp(w[0], "touch") == 0) {
        if (n < 2) { term_put("touch: usage touch FILE"); return; }
        term_resolve(w[1], np);
        term_put(api->touch(np) == 0 ? "file created" : "touch failed");
        return;
    }
    if (scmp(w[0], "rm") == 0 || scmp(w[0], "rmdir") == 0 ||
        scmp(w[0], "del") == 0 || scmp(w[0], "rd") == 0) {
        int rec = (n > 2 && scmp(w[1], "-r") == 0);
        const char *arg = rec ? (n > 2 ? w[2] : 0) : (n > 1 ? w[1] : 0);
        if (!arg) { term_put("rm: usage rm [-r] FILE"); return; }
        term_resolve(arg, np);
        int rc = api->fs_rm(np, rec || scmp(w[0], "rd") == 0 ||
                                     scmp(w[0], "rmdir") == 0);
        term_put(rc == 0 ? "removed" : "rm: failed (use rm -r for dirs)");
        return;
    }
    if (scmp(w[0], "ren") == 0 || scmp(w[0], "rename") == 0) {
        if (n < 3) { term_put("ren: usage ren OLD NEW"); return; }
        term_resolve(w[1], np);
        term_resolve(w[2], dp);
        term_put(api->fs_rename(np, dp) == 0 ? "renamed" : "ren failed");
        return;
    }
    if (scmp(w[0], "cp") == 0 || scmp(w[0], "copy") == 0 ||
        scmp(w[0], "mv") == 0 || scmp(w[0], "move") == 0) {
        int move = (w[0][0] == 'm');
        if (n < 3) { term_put("cp: usage cp SRC DST"); return; }
        term_resolve(w[1], np);
        term_resolve(w[2], dp);
        int rc = move ? api->fs_rename(np, dp) : api->fs_cp(np, dp);
        term_put(rc == 0 ? (move ? "moved" : "copied") : "failed");
        return;
    }
    if (scmp(w[0], "stat") == 0) {
        if (n < 2) { term_put("stat: usage stat FILE"); return; }
        term_resolve(w[1], np);
        int sz = api->fsize(np);
        if (sz >= 0) {
            char b[72];
            scpy(b, np);
            scat(b, ": ");
            app_uint(b, (unsigned)sz);
            scat(b, " bytes");
            term_put(b);
        } else {
            struct ls_buf b; b.n = 0;
            term_put(api->ls(np, ui_ls_cb, &b) == 0 ? "directory" : "not found");
        }
        return;
    }
    if (scmp(w[0], "tree") == 0) {
        term_resolve(n > 1 ? w[1] : 0, np);
        struct ls_buf b; b.n = 0;
        if (api->ls(np, ui_ls_cb, &b) != 0) { term_put("tree: cannot open"); return; }
        term_put(np);
        for (int i = 0; i < b.n; i++) {
            if (!b.dir[i] || scmp(b.name[i], "..") == 0) continue;
            char line[TERM_COLS + 1];
            scpy(line, "  ");
            scat(line, b.name[i]);
            scat(line, "/");
            term_put(line);
        }
        return;
    }
    if (scmp(w[0], "find") == 0) {
        if (n < 2) { term_put("find: usage find NAME"); return; }
        term_resolve(0, np);
        struct ls_buf b; b.n = 0;
        if (api->ls(np, ui_ls_cb, &b) != 0) { term_put("find: cannot open"); return; }
        int hits = 0;
        for (int i = 0; i < b.n; i++)
            if (sstr(b.name[i], w[1])) { term_put(b.name[i]); hits++; }
        if (!hits) term_put("(no matches)");
        return;
    }
    if (scmp(w[0], "df") == 0) {
        unsigned total = 0, free_kb = 0;
        api->fs_statfs(&total, &free_kb);
        char b[64];
        scpy(b, "Disk "); app_uint(b, total); scat(b, " KiB, ");
        app_uint(b, free_kb); scat(b, " KiB free");
        term_put(b);
        return;
    }
    if (scmp(w[0], "echo") == 0 || scmp(w[0], "write") == 0) {
        char text[80];
        const char *path = 0;
        int append = 0, i = 1;
        text[0] = 0;
        if (scmp(w[0], "write") == 0) {
            if (n < 3) { term_put("write: usage write FILE TEXT"); return; }
            path = w[1];
            i = 2;
        }
        for (; i < n; i++) {
            if (scmp(w[i], ">") == 0 || scmp(w[i], ">>") == 0) {
                append = w[i][1] == '>';
                if (i + 1 < n) path = w[i + 1];
                break;
            }
            if (text[0]) scat(text, " ");
            scat(text, w[i]);
        }
        if (path) term_write_redirect(text, path, append);
        else term_put(text);
        return;
    }
    /* A program started by name ("/bin/gfxdemo.ce", "snake", "hello")
     * runs here instead of being handed to the text shell, which knows
     * neither bare paths nor GUI programs.  A GUI program gets its own
     * window with the picture scaled to fit; a console one becomes a job. */
    {
        char gp[PATH_MAX];
        if (term_ce_path(w[0], gp)) { term_run_line(gp, term_cwd); return; }
    }
    /* Anything else is a REAL shell command: ps, kill, mem, format, ping,
     * curl, mount, color ... or a bare program name resolved via PATH.
     * sys_shell() captures its console output into this window. */
    term_shell(cmdline);
}

void term_submit(void) {
    catos_api_t *api = CE_API();
    if (w_term < 0 || term_edit < 0) return;
    char cmd[96];
    cmd[0] = 0;
    api->cde_get_text(term_edit, cmd, sizeof(cmd));
    api->cde_set_text(term_edit, "");
    if (!cmd[0]) return;

    /* While a job owns the window the typed line is its stdin, not a new
     * command: that is what makes an interactive program (calc, a prompt in
     * a shell script) usable inside the terminal. */
    if (cur->job > 0) {
        term_put(cmd);
        if (cur->job_stdin) {
            char line[100];
            scpy(line, cmd);
            scat(line, "\n");
            job_write(cur->job, line, slen(line));
        }
        return;
    }

    char echo[200];
    scpy(echo, "catos:");
    scat(echo, term_cwd);
    scat(echo, "$ ");
    scat(echo, cmd);
    term_put(echo);
    term_remember(cmd);
    term_dispatch(cmd);
}

/* ------------------------------------------------------------------ */
/* windows                                                             */
/* ------------------------------------------------------------------ */

static app_t *term_create(const char *cwd) {
    catos_api_t *api = CE_API();
    app_t *save = cur;
    int slot = app_alloc(AK_TERM);
    if (slot < 0) { api->write("No window slots left\n"); return 0; }
    cur = &apps[slot];
    int off = (slot * 12) % 60;
    w_term = api->cde_win_create(8 + off, 8 + off, TERM_CW, TERM_CH, "Terminal", 2);
    if (w_term < 0) { app_free(cur); cur = save; return 0; }
    api->cde_win_menubar(w_term, "File|Help");
    api->cde_win_menu_item(w_term, 0, "&Clear",    M_TERM_CLEAR, 0);
    api->cde_win_menu_item(w_term, 0, "&Close",    M_TERM_CLOSE, 0);
    api->cde_win_menu_item(w_term, 1, "&Commands", M_TERM_HELP,  0);
    api->cde_win_menu_item(w_term, 1, "&About",    M_TERM_ABOUT, 0);

    if (cwd && cwd[0]) scpy_n(term_cwd, cwd, sizeof(term_cwd));
    else scpy(term_cwd, USER_HOME);
    path_clean(term_cwd);

    /* Text-console look: one black page filling the whole client area and
     * a black input line under it.  The list also paints the paper behind
     * the prompt, so there is no white gap around the terminal. */
    term_list = api->cde_win_list(w_term, 0, 0, TERM_CW, TERM_CH - 14,
                                  TAG_TERM_LIST);
    term_edit = api->cde_win_edit(w_term, 0, TERM_CH - 14, TERM_CW, 14,
                                  "", 60, TAG_TERM_EDIT);
    api->cde_widget_style(term_list, CDE_STYLE_TERM);
    api->cde_widget_style(term_edit, CDE_STYLE_TERM);

    term_n = 0;
    term_put("CatOS cmd - full shell.  Type help.");
    term_cwd_status();
    term_refresh();
    api->cde_focus_widget(term_edit);
    api->cde_redraw();

    app_t *me = cur;
    cur = save;
    return me;
}

void term_open(const char *cwd) { term_create(cwd); }

/* Open a terminal window that owns a console program: the window title and
 * the status bar name the program, its output lands in the list and the
 * window stays usable as a shell afterwards. */
void term_open_app(const char *path) {
    char dir[PATH_MAX], full[PATH_MAX], title[32];
    scpy_n(full, path, sizeof(full));
    path_dir(dir, full);

    app_t *save = cur;
    app_t *t = term_create(dir);
    if (!t) return;
    cur = t;

    const char *base = full;
    for (const char *q = full; *q; q++) if (*q == '/') base = q + 1;
    scpy(title, "Run: ");
    scpy_n(title + 5, base, 24);
    CE_API()->cde_win_title(t->win, title);

    char echo[300];
    scpy(echo, "catos:");
    scat(echo, dir);
    scat(echo, "$ ");
    scat(echo, full);
    term_put(echo);
    term_run_line(full, dir);
    cur = save;
}

void term_close(void) {
    if (w_term < 0) return;
    /* closing the window must not leave the program running headless */
    if (cur->job > 0) {
        job_close(cur->job);
        cur->job = 0;
        cur->job_stdin = 0;
    }
    CE_API()->cde_win_close(w_term);
    app_t *a = cur;
    w_term = -1; term_list = -1; term_edit = -1;
    app_free(a);
    if (cur == a) cur = &apps[0];
}

void term_menu(int tag) {
    switch (tag) {
    case M_TERM_CLEAR: term_clear(); break;
    case M_TERM_CLOSE: term_close(); break;
    case M_TERM_HELP:  term_help(); break;
    case M_TERM_ABOUT: term_cat("/dev/version"); break;
    default: break;
    }
}
