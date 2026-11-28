/* ipc.c - Phase 2: per-process fd table, pipes and signals.
 *
 * Each process gets IPC_FD_MAX descriptors.  fd 0/1/2 are the text console;
 * file fds wrap fs_entry_t (one of the pool handles from fs.c); pipe fds
 * point at a shared ring buffer with a spinlock.  Signals are a pending
 * bitmask per pid, delivered cooperatively from PIT via ipc_poll_signals().
 */
#include "ipc.h"
#include "proc.h"
#include "fs.h"
#include "sync.h"
#include "vga.h"
#include "io.h"

#define PIPE_SIZE 256

typedef struct {
    uint8_t used;
    uint8_t kind;
    int     arg;                 /* file: fs slot index hint / pipe: pipe id */
    fs_entry_t *file;            /* FD_FILE */
} fd_t;

typedef struct {
    int      used;
    spinlock_t lock;
    char     buf[PIPE_SIZE];
    int      head, tail, count;
    int      readers, writers;   /* fd refcounts; freed when both hit 0 */
} pipe_t;

static fd_t   fdt[PROC_MAX][IPC_FD_MAX];
static pipe_t pipes[8];
static volatile uint32_t sig_pending[PROC_MAX];
/* A single global handler table (simplification: per-process handlers can
 * be layered in later; the ABI only needs install/restore semantics). */
static sig_handler_t sig_handlers[32];

static void ser_puts(const char *s) {
    while (*s) {
        while (!(inb(0x3F8 + 5) & 0x20)) { }
        outb(0x3F8, (uint8_t)*s++);
    }
}

static void memz(void *d, int n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = 0;
}

/* selftest handler (defined at the bottom of this file) */
int ipc_test_fired;
void ipc_test_handler(int sig);

void ipc_init(void) {
    memz(fdt, sizeof(fdt));
    memz(pipes, sizeof(pipes));
    memz(sig_pending, sizeof(sig_pending));
    memz(sig_handlers, sizeof(sig_handlers));
    for (int p = 0; p < PROC_MAX; p++) {
        fdt[p][STDIN_FD].used = 1;  fdt[p][STDIN_FD].kind = FD_CONSOLE;
        fdt[p][STDOUT_FD].used = 1; fdt[p][STDOUT_FD].kind = FD_CONSOLE;
        fdt[p][STDERR_FD].used = 1; fdt[p][STDERR_FD].kind = FD_CONSOLE;
    }
    for (int i = 0; i < 8; i++) spin_init(&pipes[i].lock, "pipe");
}

int ipc_fd_kind(int fd) {
    if (fd < 0 || fd >= IPC_FD_MAX) return FD_FREE;
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX) return FD_FREE;
    return fdt[pid][fd].used ? fdt[pid][fd].kind : FD_FREE;
}

int ipc_open_file(const char *path, int write) {
    (void)write;                 /* fat view is read-modify-write anyway */
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX) return -1;
    fs_entry_t *f = fs_open_file(path);
    if (!f) return -1;
    for (int fd = 0; fd < IPC_FD_MAX; fd++) {
        if (!fdt[pid][fd].used) {
            fdt[pid][fd].used = 1;
            fdt[pid][fd].kind = FD_FILE;
            fdt[pid][fd].file = f;
            return fd;
        }
    }
    fs_close_file(f);             /* table full: do not leak the handle */
    return -1;
}

int ipc_close(int fd) {
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX || fd < 0 || fd >= IPC_FD_MAX) return -1;
    fd_t *d = &fdt[pid][fd];
    if (!d->used || fd < 3) return -1;    /* cannot close stdio */
    if (d->kind == FD_FILE) fs_close_file(d->file);
    if (d->kind == FD_PIPE) {
        pipe_t *p = &pipes[d->arg];
        spin_lock(&p->lock);
        if (--p->readers <= 0 && --p->writers <= 0) p->used = 0;
        spin_unlock(&p->lock);
    }
    memz(d, sizeof(*d));
    return 0;
}

int ipc_read(int fd, char *buf, int max) {
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX || fd < 0 || fd >= IPC_FD_MAX) return -1;
    fd_t *d = &fdt[pid][fd];
    if (!d->used) return -1;
    if (d->kind == FD_CONSOLE) {
        /* console input is handled by the keyboard line editor in shell;
         * a raw fd read returns 0 (no data) rather than blocking here. */
        return 0;
    }
    if (d->kind == FD_FILE) {
        fs_entry_t *f = d->file;
        if (!f || !buf || max < 1) return -1;
        int n = fs_file_size(f);
        if (n > max) n = max;
        for (int i = 0; i < n; i++) buf[i] = f->data[i];
        return n;
    }
    if (d->kind == FD_PIPE) {
        pipe_t *p = &pipes[d->arg];
        int n = 0;
        spin_lock(&p->lock);
        while (n < max && p->count > 0) {
            buf[n++] = p->buf[p->tail];
            p->tail = (p->tail + 1) % PIPE_SIZE;
            p->count--;
        }
        spin_unlock(&p->lock);
        return n;
    }
    return -1;
}

int ipc_write(int fd, const char *buf, int len) {
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX || fd < 0 || fd >= IPC_FD_MAX) return -1;
    fd_t *d = &fdt[pid][fd];
    if (!d->used) return -1;
    if (d->kind == FD_CONSOLE) {
        if (!buf || len < 0) return -1;
        for (int i = 0; i < len; i++) vga_putc(buf[i]);
        return len;
    }
    if (d->kind == FD_PIPE) {
        pipe_t *p = &pipes[d->arg];
        int n = 0;
        spin_lock(&p->lock);
        while (n < len && p->count < PIPE_SIZE) {
            p->buf[p->head] = buf[n++];
            p->head = (p->head + 1) % PIPE_SIZE;
            p->count++;
        }
        spin_unlock(&p->lock);
        return n;
    }
    if (d->kind == FD_FILE) {
        /* file fds are read-only views for now; use fs_save() via the
         * editor API for writes (CE save() already bypasses this layer). */
        return -1;
    }
    return -1;
}

int ipc_dup2(int oldfd, int newfd) {
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX) return -1;
    if (oldfd < 0 || oldfd >= IPC_FD_MAX || newfd < 0 || newfd >= IPC_FD_MAX) return -1;
    if (oldfd == newfd) return newfd;
    if (!fdt[pid][oldfd].used) return -1;
    if (fdt[pid][newfd].used) ipc_close(newfd);
    fd_t tmp = fdt[pid][oldfd];
    fdt[pid][newfd] = tmp;
    return newfd;
}

int ipc_pipe(int out[2]) {
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX || !out) return -1;
    int pi = -1;
    for (int i = 0; i < 8; i++) if (!pipes[i].used) { pi = i; break; }
    if (pi < 0) return -1;
    pipe_t *p = &pipes[pi];
    spin_lock(&p->lock);
    p->head = p->tail = p->count = 0;
    p->readers = p->writers = 1;
    p->used = 1;
    spin_unlock(&p->lock);

    int rfd = -1, wfd = -1;
    for (int fd = 3; fd < IPC_FD_MAX; fd++) {
        if (!fdt[pid][fd].used && rfd < 0) rfd = fd;
        else if (!fdt[pid][fd].used && wfd < 0) { wfd = fd; break; }
    }
    if (rfd < 0 || wfd < 0) {
        spin_lock(&p->lock); p->used = 0; spin_unlock(&p->lock);
        return -1;
    }
    fdt[pid][rfd].used = 1; fdt[pid][rfd].kind = FD_PIPE; fdt[pid][rfd].arg = pi;
    fdt[pid][wfd].used = 1; fdt[pid][wfd].kind = FD_PIPE; fdt[pid][wfd].arg = pi;
    out[0] = rfd; out[1] = wfd;
    return 0;
}

int ipc_kill(int pid, int sig) {
    if (pid < 0 || pid >= PROC_MAX || sig <= 0) return -1;
    sig_pending[pid] |= (1u << sig);
    return 0;
}

sig_handler_t ipc_signal(int sig, sig_handler_t h) {
    if (sig <= 0 || sig >= 32) return 0;
    sig_handler_t old = sig_handlers[sig];
    sig_handlers[sig] = h;
    return old;
}

void ipc_poll_signals(void) {
    int pid = proc_current_pid();
    if (pid < 0 || pid >= PROC_MAX) return;
    uint32_t bits = sig_pending[pid];
    if (!bits) return;
    for (int sig = 1; sig < 32; sig++) {
        if (!(bits & (1u << sig))) continue;
        sig_pending[pid] &= ~(1u << sig);
        sig_handler_t h = sig_handlers[sig];
        if (h) { h(sig); return; }
        if (sig == SIGKILL || sig == SIGTERM || sig == SIGINT) {
            proc_kill(pid);
            return;
        }
    }
}

/* ---------------- selftest ---------------- */
static void report(const char *name, int ok) {
    vga_set_fg(ok ? VGA_LIGHT_GREEN : VGA_LIGHT_RED);
    vga_write(ok ? "PASS " : "FAIL ");
    vga_write(name);
    vga_write("\n");
    vga_set_fg(VGA_WHITE);
    ser_puts(ok ? "[ipc] PASS " : "[ipc] FAIL ");
    ser_puts(name);
    ser_puts("\n");
}

int ipc_selftest(void) {
    int rc = 0;
    vga_write("\n[ipc] Phase 2 selftest\n");
    ser_puts("[ipc] selftest begin\n");

    /* 1. stdio fds present */
    int ok = (ipc_fd_kind(0) == FD_CONSOLE && ipc_fd_kind(1) == FD_CONSOLE &&
              ipc_fd_kind(2) == FD_CONSOLE);
    report("stdio fd 0/1/2", ok);
    if (!ok) rc = -1;

    /* 2. pipe write/read round-trip (no scheduling needed) */
    int fds[2];
    ok = (ipc_pipe(fds) == 0);
    report("pipe create", ok);
    if (!ok) return -1;
    const char *msg = "producer|consumer";
    int n = ipc_write(fds[1], msg, 17);
    char got[32] = {0};
    int m = ipc_read(fds[0], got, sizeof(got) - 1);
    ok = (n == 17 && m == 17 && got[0] == 'p' && got[16] == 'r');
    report("pipe round-trip", ok);
    if (!ok) rc = -1;
    ipc_close(fds[0]); ipc_close(fds[1]);

    /* 3. dup2: write to a dup'd console fd reaches VGA */
    ok = (ipc_dup2(STDOUT_FD, 5) == 5 && ipc_fd_kind(5) == FD_CONSOLE);
    report("dup2 stdio", ok);
    if (!ok) rc = -1;
    ipc_close(5);

    /* 4. two files open at once do not clobber each other.
     * Use /bin apps (always installed) rather than docs that a live disk
     * may not have.  Each open must take a DISTINCT fs pool slot. */
    int before = fs_open_count();
    int fa = ipc_open_file("/bin/add.ce", 0);
    int fb = ipc_open_file("/bin/hello.ce", 0);
    ok = (fa >= 0 && fb >= 0 && fa != fb && fs_open_count() == before + 2);
    report("multi-open isolation", ok);
    if (!ok) rc = -1;
    char ba[64], bb[64];
    int na = fa >= 0 ? ipc_read(fa, ba, 63) : -1;
    int nb = fb >= 0 ? ipc_read(fb, bb, 63) : -1;
    ok = (na > 0 && nb > 0);
    report("two handles readable", ok);
    if (!ok) rc = -1;
    if (fa >= 0) ipc_close(fa);
    if (fb >= 0) ipc_close(fb);

    /* 5. signal delivery via handler (no process death) */
    ipc_test_fired = 0;
    sig_handler_t old = ipc_signal(SIGINT, ipc_test_handler);
    ipc_kill(proc_current_pid(), SIGINT);
    ipc_poll_signals();
    ok = (ipc_test_fired == 1);
    report("signal handler delivery", ok);
    if (!ok) rc = -1;
    ipc_signal(SIGINT, old);

    vga_write(rc == 0 ? "[ipc] ALL PASS\n" : "[ipc] FAILED\n");
    return rc;
}

/* exported so the handler can bump the counter without a static closure */
void ipc_test_handler(int sig) {
    (void)sig;
    ipc_test_fired++;
}
