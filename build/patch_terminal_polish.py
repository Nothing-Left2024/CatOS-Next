"""Polish the full terminal: word-wrapped output, ^A/^U line editing,
fresh version strings, and shorter help lines."""

def load(p): return open(p, encoding='utf-8').read()
def save(p, s): open(p, 'w', encoding='utf-8', newline='\n').write(s)
def rep(s, a, b, count=1, what=''):
    n = s.count(a)
    assert n == count, '%s: expected %d, got %d for %r' % (what, count, n, a[:70])
    return s.replace(a, b)

# ---------------------------------------------------------------- desktop.c
p = 'extapp/desktop.c'; s = load(p)

# 1. term_put: wrap long lines instead of truncating them (shell output
#    like the ps header or help text used to lose everything past col 34).
s = rep(s,
"""static void term_put(const char *s) {
    if (term_n < TERM_MAX) {
        scpy_n(term_buf[term_n], s, TERM_COLS + 1);
        term_n++;
    } else {
        for (int i = 1; i < TERM_MAX; i++) scpy(term_buf[i - 1], term_buf[i]);
        scpy_n(term_buf[TERM_MAX - 1], s, TERM_COLS + 1);
    }
    term_refresh();
}""",
"""static void term_put_row(const char *s) {
    if (term_n < TERM_MAX) {
        scpy_n(term_buf[term_n], s, TERM_COLS + 1);
        term_n++;
    } else {
        for (int i = 1; i < TERM_MAX; i++) scpy(term_buf[i - 1], term_buf[i]);
        scpy_n(term_buf[TERM_MAX - 1], s, TERM_COLS + 1);
    }
}

/* Wrap at the last space inside the window so real shell output is never
 * silently truncated.  A 34-column list cannot show an 80-column ps row,
 * but it can show all of it across two rows. */
static void term_put(const char *s) {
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
}""", what=p)

# 2. term_shell no longer needs its own manual wrap
s = rep(s,
"""    char row[TERM_COLS + 1];
    int rn = 0;
    row[0] = 0;
    for (int i = 0; i < n && term_out[i]; i++) {
        char c = term_out[i];
        if (c == '\\n') {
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
    if (rn) term_put(row);""",
"""    char row[TERM_COLS + 1];
    int rn = 0;
    row[0] = 0;
    for (int i = 0; i < n && term_out[i]; i++) {
        char c = term_out[i];
        if (c == '\\n') {
            term_put(row);                 /* term_put wraps long rows */
            row[0] = 0; rn = 0;
            continue;
        }
        if (rn < TERM_COLS) { row[rn++] = c; row[rn] = 0; }
    }
    if (rn) term_put(row);""", what=p)

# 3. ^A / ^U clear the input line (cmd / readline style)
s = rep(s,
"""            case CDE_EVT_KEY:
                if ((ev.key == 0x100 || ev.key == 0x101) &&   /* Up / Down */
                    w_term >= 0 && api->cde_focused_win() == w_term) {
                    term_history(ev.key == 0x100 ? -1 : 1);
                } else {
                    ed_key(ev.key);
                }
                break;""",
"""            case CDE_EVT_KEY:
                if (w_term >= 0 && api->cde_focused_win() == w_term &&
                    term_edit >= 0) {
                    if (ev.key == 0x100 || ev.key == 0x101) {  /* Up / Down */
                        term_history(ev.key == 0x100 ? -1 : 1);
                        break;
                    }
                    if (ev.key == 0x01 || ev.key == 0x15) {    /* ^A / ^U */
                        api->cde_set_text(term_edit, "");
                        api->cde_redraw();
                        break;
                    }
                }
                ed_key(ev.key);
                break;""", what=p)

# 4. shorter help lines now that term_put wraps (still keep them tidy)
s = rep(s,
"""    term_put("CatOS terminal - full shell, cmd style");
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
    term_put("Arrows: command history");""",
"""    term_put("CatOS cmd - real shell, wrapped output");
    term_put("Files  ls dir cd pwd cat type more");
    term_put(" mkdir md touch rm del rmdir rd");
    term_put(" cp copy mv move ren stat tree find");
    term_put(" echo write  > FILE  >> FILE");
    term_put("Apps   run FILE.ce [args]");
    term_put(" edit FILE  (opens GUI Editor)");
    term_put(" NAME [args] = /bin/NAME.ce");
    term_put("System reboot shutdown exit cls");
    term_put("Shell  ps kill mem df mount color");
    term_put(" ping curl dns ifconfig nettest");
    term_put(" format uname date ver help ?");
    term_put("Keys   Up/Down history  ^A clear");""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- version
p = 'src/devfs.c'; s = load(p)
s = rep(s, '"CatOS 0.11 / CDE 0.11\\n"', '"CatOS 0.13 / CDE 0.13 / cmd\\n"', what=p)
save(p, s); print('OK', p)

p = 'src/shell.c'; s = load(p)
s = rep(s, '"CatOS 0.9 shell commands\\n"', '"CatOS 0.13 shell commands\\n"', what=p)
save(p, s); print('OK', p)

p = 'extapp/desktop.c'; s = load(p)
s = rep(s, 'api->cde_enter("CatOS 0.12")', 'api->cde_enter("CatOS 0.13")', what=p)
s = rep(s, 'term_put("CatOS 0.12 / CDE 0.12");', 'term_put("CatOS 0.13 / CDE 0.13 / cmd");', what=p)
s = rep(s, 'term_put("devfs, /home/user, menus, Save As");',
        'term_put("devfs, /home/user, full cmd shell");', what=p)
save(p, s); print('OK', p, 'version labels')
print('terminal polish applied')
