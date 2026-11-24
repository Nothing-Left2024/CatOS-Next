"""API 2.10: let the GUI terminal run real shell commands with captured output.

Changes (all additive / mechanical):
  vga.h / vga.c     output capture (no pager, no hardware writes while captured)
  shell.h / shell.c抽出 shell_exec_line(line, nested) from shell_run()
  ce.h / ce_abi.h   append sys_shell(), export ce_exec_nested()
  ce.c              api_sys_shell() wrapper + table tail
  cde.c             let Up/Down reach the app (terminal command history)
"""
import io, sys

ROOT = '.'

def load(p):
    with open(p, encoding='utf-8') as f:
        return f.read()

def save(p, s):
    with open(p, 'w', encoding='utf-8', newline='\n') as f:
        f.write(s)

def rep(s, a, b, count=1, what=''):
    n = s.count(a)
    assert n == count, '%s: expected %d occurrences, got %d for %r' % (what, count, n, a[:70])
    return s.replace(a, b)

# ---------------------------------------------------------------- vga.h
p = 'include/vga.h'; s = load(p)
s = rep(s,
"""void vga_page_begin(void);
void vga_page_end(void);
int  vga_page_aborted(void);     /* 1 after the user pressed q */""",
"""void vga_page_begin(void);
void vga_page_end(void);
int  vga_page_aborted(void);     /* 1 after the user pressed q */

/* ---- console-output capture (GUI terminal) -------------------------
 * While capture is active vga_putc() appends text to the caller's buffer
 * instead of writing 0xB8000, and the pager is disabled -- a nested shell
 * command must never block on kb_getkey() while the GUI is running. */
void vga_capture_begin(char *buf, int max);
int  vga_capture_end(void);      /* returns the number of bytes captured */""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- vga.c
p = 'src/vga.c'; s = load(p)
s = rep(s,
"""static int pg_busy = 0;        /* the prompt itself must not recurse */""",
"""static int pg_busy = 0;        /* the prompt itself must not recurse */

/* console-output capture: while cap_buf != 0 all console writes go into
 * this buffer.  The GUI terminal uses it to run real shell commands while
 * mode 13h owns the display. */
static char *cap_buf = 0;
static int   cap_max = 0, cap_len = 0;

void vga_capture_begin(char *buf, int max) {
    cap_buf = buf; cap_max = max; cap_len = 0;
    if (cap_buf && cap_max > 0) cap_buf[0] = 0;
}

int vga_capture_end(void) {
    int n = cap_len;
    if (cap_buf && cap_max > 0)
        cap_buf[(n < cap_max) ? n : cap_max - 1] = 0;
    cap_buf = 0; cap_max = 0;
    return n;
}""", what=p)

s = rep(s,
"""void vga_page_begin(void) {
    pg_on = 1;""",
"""void vga_page_begin(void) {
    if (cap_buf) return;           /* pager would block on kb_getkey() */
    pg_on = 1;""", what=p)

s = rep(s,
"""void vga_page_end(void) {
    pg_on = 0;""",
"""void vga_page_end(void) {
    if (cap_buf) return;
    pg_on = 0;""", what=p)

s = rep(s,
"""int vga_page_aborted(void) { return pg_abort; }""",
"""int vga_page_aborted(void) { return cap_buf ? 0 : pg_abort; }""", what=p)

s = rep(s,
"""void vga_clear(void) {
    for (int y = 0; y < 25; y++)""",
"""void vga_clear(void) {
    if (cap_buf) {                /* a nested "clear" clears the capture */
        cap_len = 0;
        if (cap_max > 0) cap_buf[0] = 0;
        return;
    }
    for (int y = 0; y < 25; y++)""", what=p)

s = rep(s,
"""void vga_putc(char c) {
    if (pg_abort) return;          /* q at the --More-- prompt */""",
"""void vga_putc(char c) {
    if (cap_buf) {
        /* Keep printable text and newlines; drop cursor-control escapes.
         * Never touch the hardware: mode 13h is using 0xA0000 and the
         * text framebuffer is not mapped for display at that moment. */
        if (c == '\\n' || (c >= 32 && c <= 126)) {
            if (cap_len < cap_max - 1) {
                cap_buf[cap_len++] = c;
                cap_buf[cap_len] = 0;
            }
        } else if (c == '\\t') {
            if (cap_len < cap_max - 1) {
                cap_buf[cap_len++] = ' ';
                cap_buf[cap_len] = 0;
            }
        } else if (c == '\\b') {
            if (cap_len > 0) cap_buf[--cap_len] = 0;
        }
        return;
    }
    if (pg_abort) return;          /* q at the --More-- prompt */""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- shell.h
p = 'include/shell.h'; s = load(p)
s = rep(s,
"""void shell_run(void);""",
"""void shell_run(void);

/* Execute exactly one command line.  `nested` = 1 when called from the GUI
 * terminal through sys_shell(): interactive / console-switching commands
 * are refused and child programs run through ce_exec_nested() (which saves
 * and restores the caller's CE image) instead of ce_run(). */
int  shell_exec_line(const char *line, int nested);""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- ce.h
p = 'include/ce.h'; s = load(p)
s = rep(s,
"""    void     (*fs_pwd)(char *out, int max);
} catos_api_t;""",
"""    void     (*fs_pwd)(char *out, int max);

    /* ---- API 2.10: real shell inside the GUI terminal -------------- */
    /* cwd: directory to chdir into first (the terminal keeps its own cwd).
     * line: one command line.  out: captured console output, NUL-terminated.
     * Returns the number of bytes written.  Never blocks for a key. */
    int      (*sys_shell)(const char *cwd, const char *line,
                          char *out, int max);
} catos_api_t;""", what=p)
s = rep(s,
"""int  ce_run(const char *path, int argc, char **argv);""",
"""int  ce_run(const char *path, int argc, char **argv);
/* Nested CE execution: saves the caller's image/bss/argv/heap, runs the
 * child, then restores everything.  Used by exec() and by the GUI terminal
 * so a program started from the desktop does not overwrite the desktop. */
int  ce_exec_nested(const char *path, int argc, char **argv);""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- ce_abi.h
p = 'extapp/ce_abi.h'; s = load(p)
s = rep(s,
"""    void     (*fs_pwd)(char *out, int max);
} catos_api_t;""",
"""    void     (*fs_pwd)(char *out, int max);

    /* ---- API 2.10: real shell inside the GUI terminal -------------- */
    int      (*sys_shell)(const char *cwd, const char *line,
                          char *out, int max);
} catos_api_t;""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- ce.c
p = 'src/ce.c'; s = load(p)
s = rep(s, '#include "proc.h"\n', '#include "proc.h"\n#include "shell.h"\n', what=p + ' include')

s = rep(s,
"""static int api_exec(const char *path, int argc, char **argv);""",
"""int ce_exec_nested(const char *path, int argc, char **argv);""", what=p + ' fwd')

s = rep(s,
"""    api_exec,
""",
"""    ce_exec_nested,
""", what=p + ' table entry')

s = rep(s,
"""static int api_exec(const char *path, int argc, char **argv) {
    if (!path || !*path) return -1;""",
"""int ce_exec_nested(const char *path, int argc, char **argv) {
    if (!path || !*path) return -1;""", what=p + ' definition')

s = rep(s,
"""static void api_fs_pwd(char *out, int max) { fs_pwd(out, max); }""",
"""static void api_fs_pwd(char *out, int max) { fs_pwd(out, max); }

/* API 2.10: run one real shell command with its console output captured.
 * The GUI terminal is a ring-3 CE app running while mode 13h is active, so
 * the text framebuffer is not on screen.  Capture redirects every
 * vga_write() into the caller's buffer and disables the pager; the command
 * still executes the very same shell_exec_line() the text console uses. */
static int api_sys_shell(const char *cwd, const char *line,
                         char *out, int max) {
    if (!out || max <= 0 || !line) return 0;
    uint8_t saved_fg = vga_get_fg();
    if (cwd && *cwd) fs_chdir(cwd);   /* keep the kernel cwd in sync */
    vga_capture_begin(out, max);
    shell_exec_line(line, 1);
    int n = vga_capture_end();
    vga_set_fg(saved_fg);
    return n;
}""", what=p + ' wrapper')

s = rep(s,
"""    /* API 2.9 */
    api_fs_rm, api_fs_cp, api_fs_statfs, api_fs_pwd
};""",
"""    /* API 2.9 */
    api_fs_rm, api_fs_cp, api_fs_statfs, api_fs_pwd,
    /* API 2.10 */
    api_sys_shell
};""", what=p + ' table tail')
save(p, s); print('OK', p)

# ---------------------------------------------------------------- shell.c
p = 'src/shell.c'; s = load(p)

# nested-aware run helpers
s = rep(s, 'static void cmd_run(char *arg) {', 'static void cmd_run(char *arg, int nested) {', what=p + ' cmd_run sig')
s = rep(s,
"""    vga_clear();                        /* clean slate for the app */
    int rc = ce_run(file, argc, argv);""",
"""    vga_clear();                        /* clean slate for the app */
    int rc = nested ? ce_exec_nested(file, argc, argv)
                    : ce_run(file, argc, argv);""", what=p + ' cmd_run body')

s = rep(s, 'static int run_from_path(const char *cmd, char **argv, int argc) {',
        'static int run_from_path(const char *cmd, char **argv, int argc, int nested) {',
        what=p + ' run_from_path sig')
s = rep(s,
"""        int rc = ce_run(p, argc, argv);""",
"""        int rc = nested ? ce_exec_nested(p, argc, argv)
                        : ce_run(p, argc, argv);""", count=2,
        what=p + ' run_from_path bodies')

# graphical programs switch video modes and would destroy the desktop
s = rep(s,
"""/* run "cmd" as a CE program: current directory first, then /bin (PATH) */""",
"""/* A program that switches the video mode (or starts another desktop) cannot
 * be launched from inside the GUI terminal: it would tear down the CDE that
 * is hosting us.  The text console (or a QEMU reboot) is the right place. */
static int gui_unsafe_prog(const char *name) {
    static const char *bad[] = { "snake", "gfxdemo", "gfxtest", "cde_demo",
                                 "win_demo", "desktop", 0 };
    if (!name) return 0;
    for (int i = 0; bad[i]; i++) {
        const char *b = bad[i];
        for (int j = 0; name[j]; j++) {
            int k = 0;
            while (b[k] && name[j + k] == b[k]) k++;
            if (!b[k]) return 1;
        }
    }
    return 0;
}

/* run "cmd" as a CE program: current directory first, then /bin (PATH) */""", what=p + ' unsafe helper')
s = rep(s,
"""    if (!cmd || !*cmd) return -1;
    if (!fs_fs_ready()) return -1;""",
"""    if (!cmd || !*cmd) return -1;
    if (!fs_fs_ready()) return -1;
    if (nested && gui_unsafe_prog(cmd)) {
        vga_write(cmd);
        vga_write(": graphical app - start it from the text console\\n");
        return 0;
    }""", what=p + ' unsafe guard')

# replace the shell_run body with a call to the extracted dispatcher
old_loop = """    while (1) {
        prompt();
        kb_readline(input, sizeof(input));

        /* Split first token */
        char *cmd = input;
        while (*cmd == ' ') cmd++;
        char *arg = cmd;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg = 0; arg++; while (*arg == ' ') arg++; }

        if (!*cmd) continue;

"""
assert s.count(old_loop) == 1, 'shell_run loop head'
s = s.replace(old_loop, """    while (1) {
        prompt();
        kb_readline(input, sizeof(input));
        shell_exec_line(input, 0);
    }
}

/* Execute one command line.  Both the text console and the GUI terminal
 * (via sys_shell's capture) come through here, so the terminal really is
 * the full shell rather than a look-alike with a reimplemented subset. */
int shell_exec_line(const char *line, int nested) {
    char local[512];
    int li = 0;
    if (!line) return -1;
    for (; li < (int)sizeof(local) - 1 && line[li]; li++) local[li] = line[li];
    local[li] = 0;

    {
        /* Split first token */
        char *cmd = local;
        while (*cmd == ' ') cmd++;
        char *arg = cmd;
        while (*arg && *arg != ' ') arg++;
        if (*arg) { *arg = 0; arg++; while (*arg == ' ') arg++; }

        if (!*cmd) return 0;

        /* Commands that need the text console, block for keys, re-enter the
         * GUI or destroy the volume must not run nested inside the CDE. */
        if (nested) {
            if (!strcmp_(cmd, "edit")) {
                vga_write("edit: use the desktop Editor window\\n");
                return 0;
            }
            static const char *blocked[] = {
                "desktop", "gfxtest", "format", "hang", "fault",
                "memtest", "pagesweep", "spawn", 0
            };
            for (int i = 0; blocked[i]; i++)
                if (!strcmp_(cmd, blocked[i])) {
                    vga_write(cmd);
                    vga_write(": not available in the desktop terminal\\n");
                    return 0;
                }
        }

""")

# the dispatcher's tail: close the new function instead of the old loop
old_tail = """        else {
            /* not a builtin: current-dir program, then /bin (PATH), else
             * report an unknown command */
            char *argv[16];
            int argc = 1;
            argv[0] = cmd;
            argc += split_words(arg, argv + 1, 15);
            if (run_from_path(cmd, argv, argc) != 0) {
                vga_write("catos: unknown command: ");
                vga_write(cmd); vga_write("\\n");
            }
        }
    }
}
"""
new_tail = """        else {
            /* not a builtin: current-dir program, then /bin (PATH), else
             * report an unknown command */
            char *argv[16];
            int argc = 1;
            argv[0] = cmd;
            argc += split_words(arg, argv + 1, 15);
            if (gui_unsafe_prog(cmd) && nested) {
                vga_write(cmd);
                vga_write(": graphical app - start it from the text console\\n");
                return 0;
            }
            if (run_from_path(cmd, argv, argc, nested) != 0) {
                vga_write("catos: unknown command: ");
                vga_write(cmd); vga_write("\\n");
            }
        }
        return 0;
    }
}
"""
assert s.count(old_tail) == 1, 'shell_run loop tail'
s = s.replace(old_tail, new_tail)

s = rep(s, 'else if (!strcmp_(cmd, "edit"))      cmd_edit(arg);',
        'else if (!strcmp_(cmd, "edit"))      { if (nested) vga_write("edit: desktop Editor\\n"); else cmd_edit(arg); }',
        what=p + ' edit dispatch')
s = rep(s, 'else if (!strcmp_(cmd, "run"))        cmd_run(arg);',
        'else if (!strcmp_(cmd, "run"))        { if (nested && gui_unsafe_prog(arg)) { vga_write("run: graphical app - use the text console\\n"); } else cmd_run(arg, nested); }',
        what=p + ' run dispatch')
save(p, s); print('OK', p)

# ---------------------------------------------------------------- cde.c
p = 'src/cde.c'; s = load(p)
s = rep(s,
"""            } else if (k == KB_UP || k == KB_DOWN) {
                /* ignore */
            } else {""",
"""            } else if (k == KB_UP || k == KB_DOWN) {
                /* Do not swallow arrows: the GUI terminal uses them for
                 * command history (cmd-style).  consumed stays 0 so the
                 * key is pushed as CDE_EVT_KEY. */
            } else {""", what=p)
save(p, s); print('OK', p)

print('API 2.10 kernel patch applied')
