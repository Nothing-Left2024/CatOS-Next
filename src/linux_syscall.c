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

/* copy a user-space arg block into a local array (user window is mapped) */
static void ls_args(uint32_t *up, uint32_t *out) {
    for (int i = 0; i < 6; i++) out[i] = up ? up[i] : 0;
}

/* write(fd=1/2, buf, len): echo to the VGA console one byte at a time.
 * Other fds are not wired up yet (file writes go through the CE API). */
static int ls_write(uint32_t *a) {
    int fd = (int)a[0];
    const char *buf = (const char *)(uintptr_t)a[1];
    int len = (int)a[2];
    if ((fd != 1 && fd != 2) || !buf || len < 0) return -LINUX_EBADF;
    if (len > 65536) len = 65536;
    for (int i = 0; i < len; i++) {
        vga_putc(buf[i]);
        /* Mirror to COM1 so headless/serial test harnesses see Linux-ABI
         * program output (matches how CE api->write() is mirrored). */
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)buf[i]);
    }
    return len;
}

/* read(fd=0, buf, len): stub for S0; the terminal read path is added in S1
 * via the libc layer.  Return 0 (EOF) so callers never hang. */
static int ls_read(uint32_t *a) {
    int fd = (int)a[0];
    if (fd != 0) return -LINUX_EBADF;
    return 0;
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
    f->eax = (uint32_t)linux_syscall(nr, up);
    return f;
}
