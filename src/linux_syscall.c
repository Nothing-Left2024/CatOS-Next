/* linux_syscall.c - Linux i386 syscall dispatch table.
 *
 * This is the shared core for two entry points:
 *   S0  ce_syscall(nr, args) gateway  -> linux_syscall_gate() below
 *   L1  native Linux int 0x80 ABI     -> linux_syscall() directly
 *
 * Numbering follows the classic i386 table (include/linux_abi.h).  Unknown
 * calls return -ENOSYS (-38) per Linux convention; never crash on a bad nr.
 */
#include "linux_abi.h"
#include "proc.h"
#include "vga.h"
#include "rtc.h"
#include "net.h"
#include "io.h"
#include "fs.h"
#include "fat.h"
#include "vfs.h"
#include "vma.h"

/* copy a user-space arg block into a local array (user window is mapped) */
static void ls_args(uint32_t *up, uint32_t *out) {
    for (int i = 0; i < 6; i++) out[i] = up ? up[i] : 0;
}

/* ---------------- L3: per-process file descriptor table ----------------
 * fd 0/1/2 are stdio (stdin = EOF, stdout/stderr = VGA + COM1).
 * fd >= 3 are files opened on the FAT32 volume.  We keep a small static
 * table keyed by slot; files are read/written through fat_read_file /
 * fat_write_file using a static scratch buffer (the kernel has no
 * __chkstk_ms, so no large stack arrays). */
#define LS_MAX_FD  8
#define LS_FILE_BUF (128u * 1024u)
typedef struct {
    int      used;
    int      stdio_fd;          /* -1 = file/dir, 0/1/2 = stdio alias (dup) */
    uint32_t cluster;
    uint32_t size;
    uint32_t offset;
    uint32_t flags;
    int      is_dir;
    char     path[FS_PATH_MAX];
} ls_fd_t;
static ls_fd_t ls_fds[LS_MAX_FD];
static char ls_file_buf[LS_FILE_BUF + 1];

static void ls_noop_foreach_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    (void)is_dir; (void)name; (void)size; (void)ud;
}

static int ls_fd_slot(int fd) {
    if (fd < 3 || fd >= LS_MAX_FD) return -1;
    int s = fd - 3;
    return ls_fds[s].used ? s : -1;
}
static int ls_alloc_fd(void) {
    for (int s = 0; s < LS_MAX_FD - 3; s++)
        if (!ls_fds[s].used) {
            for (int i = 0; i < (int)(sizeof(ls_fd_t) / 4); i++)
                ((uint32_t *)&ls_fds[s])[i] = 0;
            ls_fds[s].used = 1;
            ls_fds[s].stdio_fd = -1;
            return s + 3;
        }
    return -1;
}

/* Return the stdio target (0/1/2) for a fd, or -1 for a file/dir fd. */
static int ls_fd_stdio(int fd) {
    if (fd == 0 || fd == 1 || fd == 2) return fd;
    int s = ls_fd_slot(fd);
    return (s >= 0) ? ls_fds[s].stdio_fd : -1;
}

static void ls_console_write(const char *buf, int len) {
    for (int i = 0; i < len; i++) {
        vga_putc(buf[i]);
        /* Mirror to COM1 so headless/serial test harnesses see Linux-ABI
         * program output (matches how CE api->write() is mirrored). */
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)buf[i]);
    }
}

/* write(fd, buf, len): console for 1/2, file for fd>=3. */
static int ls_write(uint32_t *a) {
    int fd = (int)a[0];
    const char *buf = (const char *)(uintptr_t)a[1];
    int len = (int)a[2];
    if (!buf || len < 0) return -LINUX_EFAULT;
    if (len > 65536) len = 65536;
    int std = ls_fd_stdio(fd);
    if (std == 1 || std == 2) { ls_console_write(buf, len); return len; }
    if (std == 0) return -LINUX_EBADF;
    int s = ls_fd_slot(fd);
    if (s < 0) return -LINUX_EBADF;
    ls_fd_t *f = &ls_fds[s];
    if ((f->flags & LINUX_O_ACCMODE) == LINUX_O_RDONLY) return -LINUX_EBADF;
    /* Read existing content, splice the write at offset (or append), write back. */
    uint32_t old = 0;
    if (f->size && f->size <= LS_FILE_BUF) {
        if (fat_read_file(f->cluster, f->size, ls_file_buf) != 0) return -LINUX_EIO;
        old = f->size;
    }
    uint32_t pos = (f->flags & LINUX_O_APPEND) ? old : f->offset;
    if (pos > old) pos = old;
    uint32_t need = pos + (uint32_t)len;
    if (need > LS_FILE_BUF) return -LINUX_ENOMEM;
    for (int i = 0; i < len; i++) ls_file_buf[pos + i] = buf[i];
    if (fat_write_file(f->cluster, ls_file_buf, need) != 0) return -LINUX_EIO;
    f->size = need;
    f->offset = need;
    return len;
}

/* read(fd, buf, len): EOF for stdin, file bytes for fd>=3. */
static int ls_read(uint32_t *a) {
    int fd = (int)a[0];
    char *buf = (char *)(uintptr_t)a[1];
    int len = (int)a[2];
    int std = ls_fd_stdio(fd);
    if (std == 0) return 0;   /* stdin: EOF so callers never hang */
    if (std == 1 || std == 2) return -LINUX_EBADF;
    int s = ls_fd_slot(fd);
    if (s < 0) return -LINUX_EBADF;
    ls_fd_t *f = &ls_fds[s];
    if ((f->flags & LINUX_O_ACCMODE) == LINUX_O_WRONLY) return -LINUX_EBADF;
    if (!buf || len < 0) return -LINUX_EFAULT;
    if (f->offset >= f->size) return 0;
    uint32_t avail = f->size - f->offset;
    uint32_t n = (uint32_t)len < avail ? (uint32_t)len : avail;
    if (n > LS_FILE_BUF) n = LS_FILE_BUF;
    if (fat_read_file(f->cluster, f->size, ls_file_buf) != 0) return -LINUX_EIO;
    for (uint32_t i = 0; i < n; i++) buf[i] = ls_file_buf[f->offset + i];
    f->offset += n;
    return (int)n;
}

/* open(path, flags, mode): map onto the FAT32 volume. */
static int ls_open(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    uint32_t flags = a[1];
    if (!path || !*path) return -LINUX_EFAULT;
    char abs[FS_PATH_MAX];
    int plen = 0;
    while (path[plen] && plen < (int)sizeof(abs) - 1) { abs[plen] = path[plen]; plen++; }
    abs[plen] = 0;
    uint32_t clus = 0, size = 0;
    int exist = (fs_resolve_file(abs, &clus, &size) == 0);
    int is_dir = 0;
    if (!exist) {
        /* fs_resolve_file rejects directories; check if this is one. */
        if (fs_foreach(abs, ls_noop_foreach_cb, 0) == 0) { is_dir = 1; exist = 1; }
    }
    if (!exist) {
        if (!(flags & LINUX_O_CREAT)) return -LINUX_ENOENT;
        if (fs_write_text(abs, "", 0) != 0) return -LINUX_EIO;
        if (fs_resolve_file(abs, &clus, &size) != 0) return -LINUX_ENOENT;
    }
    int fd = ls_alloc_fd();
    if (fd < 0) return -LINUX_ENOMEM;
    ls_fd_t *f = &ls_fds[fd - 3];
    f->is_dir = is_dir;
    f->cluster = clus;
    f->size = size;
    f->offset = (flags & LINUX_O_APPEND) ? size : 0;
    f->flags = flags;
    int p = 0;
    while (abs[p] && p < (int)sizeof(f->path) - 1) { f->path[p] = abs[p]; p++; }
    f->path[p] = 0;
    if ((flags & LINUX_O_TRUNC) && (flags & (LINUX_O_WRONLY | LINUX_O_RDWR))) {
        if (fat_write_file(clus, "", 0) != 0) { f->used = 0; return -LINUX_EIO; }
        f->size = 0; f->offset = 0;
    }
    return fd;
}

static int ls_close(uint32_t *a) {
    int fd = (int)a[0];
    int s = ls_fd_slot(fd);
    if (s < 0) return -LINUX_EBADF;
    ls_fds[s].used = 0;
    return 0;
}

static int ls_lseek(uint32_t *a) {
    int fd = (int)a[0];
    int off = (int)a[1];
    int whence = (int)a[2];   /* 0=SET 1=CUR 2=END */
    int s = ls_fd_slot(fd);
    if (s < 0) return -LINUX_EBADF;
    ls_fd_t *f = &ls_fds[s];
    uint32_t base = 0;
    if (whence == 1) base = f->offset;
    else if (whence == 2) base = f->size;
    else if (whence != 0) return -LINUX_EINVAL;
    int64_t np = (int64_t)base + off;
    if (np < 0) return -LINUX_EINVAL;
    f->offset = (uint32_t)np;
    return (int)f->offset;
}

/* Linux i386 stat struct (68 bytes) */
typedef struct {
    uint32_t st_dev, st_ino, st_mode, st_nlink, st_uid, st_gid, st_rdev;
    uint32_t st_size, st_blksize, st_blocks, st_atime, st_mtime, st_ctime;
} ls_stat_t;

static void ls_stat_fill(ls_stat_t *st, uint32_t size, int is_dir) {
    for (int i = 0; i < (int)(sizeof(*st) / 4); i++) ((uint32_t *)st)[i] = 0;
    st->st_mode = is_dir ? 0x41ED : 0x81A4;  /* S_IFDIR|0755 / S_IFREG|0644 */
    st->st_nlink = is_dir ? 2 : 1;
    st->st_size = size;
    st->st_blksize = 512;
    st->st_blocks = (size + 511) / 512;
    st->st_mtime = st->st_atime = st->st_ctime = rtc_epoch();
}

static int ls_stat(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    ls_stat_t *st = (ls_stat_t *)(uintptr_t)a[1];
    if (!path || !st) return -LINUX_EFAULT;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) {
        /* vfs_stat handles the /cd ISO mount */
        int is_dir = 0;
        if (vfs_stat(path, &size, &is_dir) != 0) return -LINUX_ENOENT;
        ls_stat_fill(st, size, is_dir);
        return 0;
    }
    int is_dir = (fs_foreach(path, ls_noop_foreach_cb, 0) == 0);
    ls_stat_fill(st, size, is_dir);
    return 0;
}

static int ls_fstat(uint32_t *a) {
    int fd = (int)a[0];
    ls_stat_t *st = (ls_stat_t *)(uintptr_t)a[1];
    if (!st) return -LINUX_EFAULT;
    if (fd == 0 || fd == 1 || fd == 2) {
        ls_stat_fill(st, 0, 0);   /* character device-ish stdio */
        st->st_mode = 0x21A4;     /* S_IFCHR|0644 */
        return 0;
    }
    int s = ls_fd_slot(fd);
    if (s < 0) return -LINUX_EBADF;
    ls_stat_fill(st, ls_fds[s].size, 0);
    return 0;
}

/* getdents64(fd, dirp, count): emit Linux dirent64 records for a directory.
 * We resolve the directory from the fd's path (fd must be opened on a dir). */
struct linux_dirent64 {
    uint64_t d_ino;
    int64_t  d_off;
    uint16_t d_reclen;
    uint8_t  d_type;
    uint8_t  d_name[];
};
typedef struct {
    uint8_t *out;
    int max, used, skip;
} ls_dents_ctx_t;
static void ls_dents_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    (void)size;
    ls_dents_ctx_t *c = (ls_dents_ctx_t *)ud;
    int nlen = 0; while (name[nlen] && nlen < 200) nlen++;
    int reclen = (int)(sizeof(struct linux_dirent64) + nlen + 2);
    reclen = (reclen + 7) & ~7;
    if (c->used + reclen > c->max) return;
    if (c->skip > 0) { c->skip--; return; }
    uint8_t *p = c->out + c->used;
    for (int i = 0; i < reclen; i++) p[i] = 0;
    struct linux_dirent64 *d = (struct linux_dirent64 *)p;
    d->d_ino = 1;
    d->d_off = c->used + reclen;
    d->d_reclen = (uint16_t)reclen;
    d->d_type = is_dir ? 4 : 8;   /* DT_DIR / DT_REG */
    for (int i = 0; i < nlen; i++) d->d_name[i] = name[i];
    c->used += reclen;
}
static int ls_getdents64(uint32_t *a) {
    int fd = (int)a[0];
    uint8_t *buf = (uint8_t *)(uintptr_t)a[1];
    int count = (int)a[2];
    int s = ls_fd_slot(fd);
    if (s < 0 || !ls_fds[s].is_dir || !buf || count <= 0) return -LINUX_EINVAL;
    ls_dents_ctx_t c = { buf, count, 0, (int)ls_fds[s].offset };
    if (fs_foreach(ls_fds[s].path, ls_dents_cb, &c) != 0) return -LINUX_ENOENT;
    ls_fds[s].offset = (uint32_t)c.skip;
    return c.used;
}



/* gettimeofday/time: wall-clock epoch seconds from the CMOS RTC (S2), plus
 * a 100 Hz PIT tick fraction for microseconds. */
static int ls_gettimeofday(uint32_t *a) {
    uint32_t *tv = (uint32_t *)(uintptr_t)a[0];
    if (tv) {
        tv[0] = rtc_epoch();
        tv[1] = (uint32_t)(proc_ticks() % 100) * 10000;
    }
    return 0;
}

static int ls_time(uint32_t *a) {
    uint32_t *tloc = (uint32_t *)(uintptr_t)a[0];
    unsigned int now = rtc_epoch();
    if (tloc) *tloc = now;
    return (int)now;
}

struct linux_utsname { char sysname[65], nodename[65], release[65], version[65], machine[65], domainname[65]; };
static int ls_uname(uint32_t *a) {
    struct linux_utsname *u = (struct linux_utsname *)(uintptr_t)a[0];
    if (!u) return -LINUX_EFAULT;
    const char *f[6] = { "CatOS", "catos", "1.0", "linux-abi", "i686", "catos.local" };
    char *d[6] = { u->sysname, u->nodename, u->release, u->version, u->machine, u->domainname };
    for (int k = 0; k < 6; k++) {
        int i = 0;
        while (f[k][i] && i < 64) { d[k][i] = f[k][i]; i++; }
        d[k][i] = 0;
    }
    return 0;
}

/* brk: S0 provides a flat bump arena in the high VMA window.  S1's libc
 * malloc builds a free list on top of this.  brk(0) = current break. */
static uint32_t ls_brk_base = 0;
static int ls_brk(uint32_t *a) {
    uint32_t req = a[0];
    if (req == 0) return (int)ls_brk_base;
    /* lazy init: first break lands at 0x50000000 in the high user window */
    if (!ls_brk_base) ls_brk_base = 0x50000000;
    if (req > ls_brk_base && req < 0x7FFFF000) ls_brk_base = req;
    else if (req < ls_brk_base) ls_brk_base = req;
    return (int)ls_brk_base;
}

/* socketcall (102) subcall 20: CATOS_HTTPS_GET(url, buf, max).
 * Exposes T4 HTTP/1.1 fetch through the S0 gateway (no new ABI slot).
 * a[0]=20 (subcall), a[1]=url*, a[2]=buf*, a[3]=max. */
#define CATOS_SC_HTTPS_GET 20
static int ls_socketcall(uint32_t *a) {
    if ((int)a[0] != CATOS_SC_HTTPS_GET) return -LINUX_ENOSYS;
    const char *url = (const char *)(uintptr_t)a[1];
    char *buf = (char *)(uintptr_t)a[2];
    int max = (int)a[3];
    if (!url || !buf || max<=0) return -LINUX_EINVAL;
    if (max > 65536) max = 65536;
    int n = net_fetch(url, buf, max);
    if (n < 0) return -LINUX_EAGAIN;   /* map fetch error to a Linux errno */
    return n;
}

/* ---------------- L3: memory / path / misc syscalls ---------------- */

/* mmap2(addr, len, prot, flags, fd, pgoffset): anonymous private mappings
 * go to the high 1 GiB VMA window.  vma_mmap returns 0 on failure. */
static int ls_mmap2(uint32_t *a) {
    uint32_t addr = a[0], len = a[1], prot = a[2], flags = a[3];
    /* MAP_ANONYMOUS (0x20) required; file-backed mmap not supported yet. */
    if (!(flags & LINUX_MAP_ANON)) return -LINUX_ENOTSUP;
    int vflags = VMA_MAP_ANON;
    if (flags & LINUX_MAP_FIXED) vflags |= VMA_MAP_FIXED;
    int owner = proc_mem_owner(proc_current_pid());
    uint32_t r = vma_mmap(owner, addr, len, (int)prot & 7, vflags);
    return r ? (int)r : -LINUX_ENOMEM;
}

static int ls_munmap(uint32_t *a) {
    int owner = proc_mem_owner(proc_current_pid());
    return vma_munmap(owner, a[0], a[1]) == 0 ? 0 : -LINUX_EINVAL;
}

static int ls_mprotect(uint32_t *a) {
    int owner = proc_mem_owner(proc_current_pid());
    return vma_mprotect(owner, a[0], a[1], (int)a[2] & 7) == 0 ? 0 : -LINUX_EINVAL;
}

static int ls_access(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    if (!path || !*path) return -LINUX_EFAULT;
    uint32_t clus = 0, size = 0;
    if (vfs_exists(path)) return 0;
    if (fs_resolve_file(path, &clus, &size) == 0) return 0;
    return -LINUX_ENOENT;
}

static int ls_chdir(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    if (!path) return -LINUX_EFAULT;
    return fs_chdir(path) == 0 ? 0 : -LINUX_ENOENT;
}

static int ls_getcwd(uint32_t *a) {
    char *buf = (char *)(uintptr_t)a[0];
    int size = (int)a[1];
    if (!buf || size <= 0) return -LINUX_EFAULT;
    char tmp[FS_PATH_MAX];
    fs_pwd(tmp, (int)sizeof(tmp));
    int n = 0; while (tmp[n] && n < size) n++;
    if (n >= size) return -LINUX_EINVAL;
    for (int i = 0; i <= n; i++) buf[i] = tmp[i];
    return n + 1;   /* Linux getcwd includes the NUL */
}

static int ls_fcntl(uint32_t *a) {
    int fd = (int)a[0], cmd = (int)a[1];
    if (cmd == 1) return 0;   /* F_GETFD */
    if (cmd == 2) return 0;   /* F_SETFD */
    if (fd < 0 || fd >= LS_MAX_FD) return -LINUX_EBADF;
    return -LINUX_EINVAL;
}

/* dup(oldfd) / dup2(oldfd, newfd): copy a fd slot, including stdio aliases. */
static int ls_dup_impl(int oldfd, int newfd) {
    if (oldfd < 0 || oldfd >= LS_MAX_FD) return -LINUX_EBADF;
    int std = ls_fd_stdio(oldfd);
    int olds = (std < 0) ? ls_fd_slot(oldfd) : -1;
    if (std < 0 && olds < 0) return -LINUX_EBADF;
    if (newfd < 0 || newfd >= LS_MAX_FD) return -LINUX_EBADF;
    if (newfd == oldfd) return newfd;
    if (newfd < 3) {
        /* Replacing 0/1/2 is not supported: stdio writes to the console
         * directly and cannot be retargeted to an arbitrary file slot. */
        return -LINUX_EINVAL;
    }
    int news = newfd - 3;
    if (ls_fds[news].used) ls_fds[news].used = 0;   /* dup2 closes newfd first */
    if (std >= 0) {
        for (int i = 0; i < (int)(sizeof(ls_fd_t) / 4); i++)
            ((uint32_t *)&ls_fds[news])[i] = 0;
        ls_fds[news].used = 1;
        ls_fds[news].stdio_fd = std;
    } else {
        ls_fds[news] = ls_fds[olds];
        ls_fds[news].used = 1;
    }
    return newfd;
}
static int ls_dup(uint32_t *a) {
    int fd = ls_alloc_fd();
    if (fd < 0) return -LINUX_ENOMEM;
    /* Undo the alloc and let ls_dup_impl fill it at that exact slot. */
    ls_fds[fd - 3].used = 0;
    return ls_dup_impl((int)a[0], fd);
}
static int ls_dup2(uint32_t *a) { return ls_dup_impl((int)a[0], (int)a[1]); }

/* POSIX file/directory operations mapped onto the FAT32 fs layer. */
static int ls_mkdir(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    if (!path || !*path) return -LINUX_EFAULT;
    int rc = fs_mkdir(path);
    if (rc == FS_OK) return 0;
    if (rc == FS_ERR_EXIST) return -LINUX_EEXIST;
    return -LINUX_EINVAL;
}
static int ls_rmdir(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    if (!path || !*path) return -LINUX_EFAULT;
    int rc = fs_remove(path, 0);
    return rc == FS_OK ? 0 : -LINUX_ENOENT;
}
static int ls_unlink(uint32_t *a) {
    const char *path = (const char *)(uintptr_t)a[0];
    if (!path || !*path) return -LINUX_EFAULT;
    int rc = fs_remove(path, 0);
    return rc == FS_OK ? 0 : -LINUX_ENOENT;
}
static int ls_rename(uint32_t *a) {
    const char *src = (const char *)(uintptr_t)a[0];
    const char *dst = (const char *)(uintptr_t)a[1];
    if (!src || !*src || !dst || !*dst) return -LINUX_EFAULT;
    int rc = fs_rename(src, dst);
    return rc == FS_OK ? 0 : -LINUX_ENOENT;
}

/* clock_gettime(clk_id, struct timespec*): i386 timespec is 2x uint32. */
static int ls_clock_gettime(uint32_t *a) {
    uint32_t *ts = (uint32_t *)(uintptr_t)a[1];
    if (!ts) return -LINUX_EFAULT;
    uint32_t sec = rtc_epoch();
    uint32_t nsec = (uint32_t)(proc_ticks() % 100) * 10000000u;
    if ((int)a[0] == 1) {          /* CLOCK_MONOTONIC: uptime since boot */
        sec = proc_ticks() / 100;
        nsec = (uint32_t)(proc_ticks() % 100) * 10000000u;
    } else if ((int)a[0] != 0) {   /* CLOCK_REALTIME */
        return -LINUX_EINVAL;
    }
    ts[0] = sec;
    ts[1] = nsec;
    return 0;
}

/* times(struct tms*): i386 tms is 4x uint32, returns uptime in ticks. */
static int ls_times(uint32_t *a) {
    uint32_t *tms = (uint32_t *)(uintptr_t)a[0];
    if (tms) for (int i = 0; i < 4; i++) tms[i] = 0;
    return (int)proc_ticks();
}

/* Core dispatcher.  Returns >=0 or -errno. */
int linux_syscall(int nr, uint32_t *args) {
    uint32_t a[6];
    ls_args(args, a);
    switch (nr) {
        case __NR_getpid:    return proc_current_pid();
        case __NR_getppid:   return 0;
        case __NR_getuid:    return 0;
        case __NR_geteuid:   return 0;
        case __NR_getgid:    return 0;
        case __NR_getegid:   return 0;
        case __NR_write:     return ls_write(a);
        case __NR_read:      return ls_read(a);
        case __NR_open:      return ls_open(a);
        case __NR_close:     return ls_close(a);
        case __NR_lseek:     return ls_lseek(a);
        case __NR_stat:      return ls_stat(a);
        case __NR_fstat:     return ls_fstat(a);
        case __NR_getdents64:return ls_getdents64(a);
        case __NR_mmap2:     return ls_mmap2(a);
        case __NR_munmap:    return ls_munmap(a);
        case __NR_mprotect:  return ls_mprotect(a);
        case __NR_access:    return ls_access(a);
        case __NR_chdir:     return ls_chdir(a);
        case __NR_getcwd:    return ls_getcwd(a);
        case __NR_fcntl:     return ls_fcntl(a);
        case __NR_dup:       return ls_dup(a);
        case __NR_dup2:      return ls_dup2(a);
        case __NR_mkdir:     return ls_mkdir(a);
        case __NR_rmdir:     return ls_rmdir(a);
        case __NR_unlink:    return ls_unlink(a);
        case __NR_rename:    return ls_rename(a);
        case __NR_clock_gettime: return ls_clock_gettime(a);
        case __NR_times:     return ls_times(a);
        case __NR_wait4:     return proc_wait((int)a[0]);
        case __NR_waitpid:   return proc_wait((int)a[0]);
        case __NR_gettimeofday: return ls_gettimeofday(a);
        case __NR_time:      return ls_time(a);
        case __NR_uname:     return ls_uname(a);
        case __NR_brk:       return ls_brk(a);
        case __NR_socketcall: return ls_socketcall(a);
        case __NR_sched_yield: proc_sleep_ticks(0); return 0;
        case __NR_nanosleep: proc_sleep_ticks(1); return 0;
        default:             return -LINUX_ENOSYS;
    }
}

/* Gateway entry used by the S0 ce_syscall slot.  f is the trap frame so exit
 * can terminate the caller properly; returns the frame to resume. */
frame_t *linux_syscall_gate(int nr, uint32_t *up, frame_t *f) {
    if (nr == __NR_exit || nr == __NR_exit_group) {
        uint32_t code = up ? up[0] : 0;
        return proc_exit_current(f, (int)(code & 0xFF));
    }
    if (nr == __NR_fork || nr == __NR_vfork) {
        /* fork creates a second frame (child eax=0); parent continues here
         * with eax=child pid.  Same gate-level handling as CE fork. */
        int child = proc_fork(f);
        f->eax = (uint32_t)child;
        return f;
    }
    f->eax = (uint32_t)linux_syscall(nr, up);
    return f;
}
