"""Fix the GUI terminal's `run`: nested exec clobbered the caller's image.

CE_LOAD_BASE (0x2000000) is also USER_BASE, so for a ring-3 CE app it is its
OWN private code window.  ce_exec_nested() saves only `ce_loaded_size` bytes,
but that variable is set exclusively by the ring-0 loader path -- for a
ring-3 caller it is 0.  The child therefore overwrote the desktop's code and
the process faulted (vec=14, eip=0x02000220, cs=0x1b) on return.

Fix: launch the child as an independent ring-3 process (proc_spawn+wait).
That process owns a fresh page directory, so the caller's window is never
touched and its console output is still captured by the kernel-side buffer.
"""

def load(p): return open(p, encoding='utf-8').read()
def save(p, s): open(p, 'w', encoding='utf-8', newline='\n').write(s)
def rep(s, a, b, count=1, what=''):
    n = s.count(a)
    assert n == count, '%s: expected %d, got %d for %r' % (what, count, n, a[:70])
    return s.replace(a, b)

# ---------------------------------------------------------------- ce.h
p = 'include/ce.h'; s = load(p)
s = rep(s,
"""int  ce_exec_nested(const char *path, int argc, char **argv);""",
"""int  ce_exec_nested(const char *path, int argc, char **argv);
/* Launch a child in a SEPARATE ring-3 address space and wait for it.
 * Used when a GUI (ring-3) app asks the shell to `run` a program: unlike
 * ce_exec_nested() this cannot overwrite the caller's code window. */
int  ce_run_nested(const char *path, int argc, char **argv);""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- ce.c
p = 'src/ce.c'; s = load(p)
s = rep(s,
"""/* exec support: run a CE program on a freshly allocated per-level stack,""",
"""/* GUI-terminal `run`: an independent ring-3 process, never a nested exec.
 * proc_spawn() builds a private page directory and loads the child there,
 * so the caller's USER_BASE window (which is ALSO CE_LOAD_BASE) stays
 * untouched.  proc_wait() yields to the PIT until the child is a zombie.
 * Without paging there is no safe isolation, so refuse instead of
 * corrupting the caller. */
int ce_run_nested(const char *path, int argc, char **argv) {
    if (!paging_enabled() || !proc_ready()) return -1;
    int pid = proc_spawn(path, argc, argv);
    if (pid < 0) return pid;
    return proc_wait(pid);
}

/* exec support: run a CE program on a freshly allocated per-level stack,""", what=p)
save(p, s); print('OK', p)

# ---------------------------------------------------------------- shell.c
p = 'src/shell.c'; s = load(p)
s = rep(s,
"""    int rc = nested ? ce_exec_nested(file, argc, argv)
                    : ce_run(file, argc, argv);""",
"""    int rc = nested ? ce_run_nested(file, argc, argv)
                    : ce_run(file, argc, argv);""", what=p)
s = rep(s,
"""        int rc = nested ? ce_exec_nested(p, argc, argv)
                        : ce_run(p, argc, argv);""",
"""        int rc = nested ? ce_run_nested(p, argc, argv)
                        : ce_run(p, argc, argv);""", count=2, what=p)
save(p, s); print('OK', p)
print('nested run patch applied')
