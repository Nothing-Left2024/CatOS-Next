"""Make the GUI Terminal a real cmd: forward unknown commands to the kernel
shell (API 2.10 sys_shell), add reboot/edit/run/shutdown, cmd aliases,
wrapped captured output and Up/Down command history."""

def load(p):
    return open(p, encoding='utf-8').read()

def save(p, s):
    open(p, 'w', encoding='utf-8', newline='\n').write(s)

def rep(s, a, b, count=1, what=''):
    n = s.count(a)
    assert n == count, '%s: expected %d, got %d for %r' % (what, count, n, a[:70])
    return s.replace(a, b)

p = 'extapp/desktop.c'
s = load(p)

# ---------------------------------------------------------------- header
s = rep(s,
""" *   Terminal     - command line with a fairly complete command set""",
""" *   Terminal     - a real cmd: GUI-native commands plus every shell command
 *                   forwarded to the kernel with its output captured""", what=p)
s = rep(s,
""" * API 2.9 adds fs_rm / fs_cp / fs_statfs / fs_pwd for the terminal.""",
""" * API 2.9 adds fs_rm / fs_cp / fs_statfs / fs_pwd for the terminal.
 * API 2.10 adds sys_shell(cwd, line, out, max): the terminal forwards any
 * command it does not implement itself to the real shell, so ps / ping /
 * kill / format / bare program names all behave exactly as at the console.""", what=p)

# ---------------------------------------------------------------- forward decl
s = rep(s,
"""static void term_cat(const char *path);
static void fm_load(const char *path);""",
"""static void term_cat(const char *path);
static void shutdown_desktop(void);
static void fm_load(const char *path);""", what=p + ' fwd decl')

# ---------------------------------------------------------------- state
s = rep(s,
"""static char        term_cwd[PATH_MAX] = USER_HOME;
static char        term_file[4096];""",
"""static char        term_cwd[PATH_MAX] = USER_HOME;
static char        term_file[4096];      /* file reads + captured shell output */
#define SHELL_OUT 4096
static char        term_out[SHELL_OUT];
#define HIST_MAX  16
static char        term_hist[HIST_MAX][96];
static int         term_hist_n = 0;      /* number of commands remembered */
static int         term_hist_pos = 0;    /* 0..term_hist_n, n = current line */""", what=p + ' state')

# ---------------------------------------------------------------- helper
helper = r'''
/* Run a command through the REAL kernel shell and show its console output
 * in this window.  sys_shell() chdir's to our cwd, captures every vga_write
 * into term_out and disables the pager, so nothing can block on a keypress.
 * Long lines are wrapped to the terminal's 34-column list instead of being
 * silently truncated. */
static void term_shell(const char *line) {
    catos_api_t *api = CE_API();
    term_out[0] = 0;
    int n = api->sys_shell(term_cwd, line, term_out, SHELL_OUT);
    if (n <= 0 || term_out[0] == 0) return;   /* e.g. "clear" / empty output */

    char row[TERM_COLS + 1];
    int rn = 0;
    row[0] = 0;
    for (int i = 0; i < n && term_out[i]; i++) {
        char c = term_out[i];
        if (c == '\n') {
            term_put(row);
            row[0] = 0; rn = 0;
            continue;
        }
        if (rn < TERM_COLS) { row[rn++] = c; row[rn] = 0; }
        else {
            term_put(row);                 /* wrap a long console line */
            row[0] = c; row[1] = 0; rn = 1;
        }
    }
    if (rn) term_put(row);
}

/* cmd-style history: Up walks back, Down walks forward, beyond the newest
 * entry the input line is cleared. */
static void term_history(int dir) {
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
        return;                              /* no duplicate consecutive entries */
    }
    if (term_hist_n == HIST_MAX) {
        for (int i = 1; i < HIST_MAX; i++) scpy(term_hist[i - 1], term_hist[i]);
        term_hist_n--;
    }
    scpy_n(term_hist[term_hist_n], cmd, 96);
    term_hist_n++;
    term_hist_pos = term_hist_n;
}

'''
s = rep(s, 'static void term_help(void) {', helper + 'static void term_help(void) {', what=p + ' helper')

# ---------------------------------------------------------------- help
s = rep(s,
"""static void term_help(void) {
    term_put("ls cd pwd cat mkdir touch rm rmdir");
    term_put("cp mv echo write stat tree find");
    term_put("df free uptime meminfo dev date");
    term_put("ver uname whoami hostname about");
    term_put("clear help exit   (> write, >> append)");
}""",
"""static void term_help(void) {
    term_put("CatOS terminal - full shell, cmd style");
    term_put("Files: ls dir cd pwd cat type more");
    term_put(" mkdir md touch rm del rmdir rd");
    term_put(" cp copy mv move ren stat tree find");
    term_put(" echo write  (> write, >> append)");
    term_put("Apps: run FILE.ce [args]   edit FILE");
    term_put(" <name> [args]  runs /bin/<name>.ce");
    term_put("System: reboot shutdown exit cls clear");
    term_put("Shell: ps kill mem df mount color");
    term_put(" ping curl dns udp ifconfig nettest");
    term_put(" format uname date ver help ?");
    term_put("Arrows: command history");
}""", what=p + ' help')

# ---------------------------------------------------------------- dispatch
s = rep(s,
"""    int n = split_words(buf, w, 8);
    if (n == 0) return;

    if (scmp(w[0], "help") == 0 || scmp(w[0], "?") == 0) { term_help(); return; }""",
"""    int n = split_words(buf, w, 8);
    if (n == 0) return;

    /* reboot / shutdown: real machine actions, not console tricks */
    if (scmp(w[0], "reboot") == 0 || scmp(w[0], "restart") == 0) {
        term_put("Rebooting...");
        api->reboot();
        return;                       /* never returns on real hardware */
    }
    if (scmp(w[0], "shutdown") == 0 || scmp(w[0], "logoff") == 0) {
        shutdown_desktop();
        return;
    }
    /* "edit FILE" opens the desktop's GUI Editor (the text-mode nano
     * editor would block on kb_getkey and is not available in a GUI). */
    if (scmp(w[0], "edit") == 0 || scmp(w[0], "notepad") == 0) {
        char ep[PATH_MAX];
        term_resolve(n > 1 ? w[1] : 0, ep);
        if (n > 1) open_editor(ep); else open_editor("");
        return;
    }
    /* "desktop" would recursively start another CDE on top of this one */
    if (scmp(w[0], "desktop") == 0) {
        term_put("desktop: already running");
        return;
    }

    /* cmd aliases for commands the GUI implements under another name */
    if (scmp(w[0], "type") == 0 || scmp(w[0], "more") == 0) {
        if (n < 2) { term_put("type: usage type FILE"); return; }
        term_resolve(w[1], np);
        term_cat(np);
        return;
    }
    if (scmp(w[0], "md") == 0) {                 /* mkdir */
        if (n < 2) { term_put("md: usage md DIR"); return; }
        term_resolve(w[1], np);
        term_put(api->mkdir(np) == 0 ? "folder created" : "md failed");
        return;
    }
    if (scmp(w[0], "rd") == 0) {                 /* rmdir */
        if (n < 2) { term_put("rd: usage rd DIR"); return; }
        term_resolve(w[1], np);
        term_put(api->fs_rm(np, 1) == 0 ? "removed" : "rd failed");
        return;
    }
    if (scmp(w[0], "ren") == 0 || scmp(w[0], "move") == 0) {
        if (n < 3) { term_put("ren: usage ren OLD NEW"); return; }
        term_resolve(w[1], np);
        term_resolve(w[2], dp);
        int rc = api->fs_cp(np, dp);
        if (rc == 0) api->fs_rm(np, 0);
        term_put(rc == 0 ? "renamed" : "ren failed");
        return;
    }

    if (scmp(w[0], "help") == 0 || scmp(w[0], "?") == 0) { term_help(); return; }""", what=p + ' dispatch head')

s = rep(s,
"""    term_put("unknown command; type help");
}""",
"""    /* Anything else is a REAL shell command: ps, kill, mem, format, ping,
     * curl, mount, color, nettest ... or a bare program name resolved via
     * PATH.  sys_shell() captures its console output into this window. */
    term_shell(cmdline);
}""", what=p + ' dispatch tail')

# ---------------------------------------------------------------- submit
s = rep(s,
"""    if (cmd[0]) {
        char echo[100];
        scpy(echo, "> ");
        scat(echo, cmd);
        term_put(echo);
        term_dispatch(cmd);
    }""",
"""    if (cmd[0]) {
        char echo[100];
        scpy(echo, "> ");
        scat(echo, cmd);
        term_put(echo);
        term_remember(cmd);
        term_dispatch(cmd);
    }""", what=p + ' submit')

# ---------------------------------------------------------------- banner
s = rep(s,
"""    term_put("CatOS 0.12 terminal - type help");""",
"""    term_put("CatOS cmd - full shell.  Type help.");""", what=p + ' banner')

# ---------------------------------------------------------------- key events
s = rep(s,
"""            case CDE_EVT_KEY:
                ed_key(ev.key);
                break;""",
"""            case CDE_EVT_KEY:
                if ((ev.key == 0x100 || ev.key == 0x101) &&   /* Up / Down */
                    w_term >= 0 && api->cde_focused_win() == w_term) {
                    term_history(ev.key == 0x100 ? -1 : 1);
                } else {
                    ed_key(ev.key);
                }
                break;""", what=p + ' key events')

save(p, s)
print('desktop.c terminal patch applied')
