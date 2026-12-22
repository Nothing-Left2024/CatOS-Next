#include "ce.h"
#include "vga.h"
#include "keyboard.h"
#include "rtc.h"
#include "fs.h"
#include "fat.h"
#include "net.h"
#include "gfx.h"
#include "mouse.h"
#include "cde.h"
#include "io.h"
#include "paging.h"
#include "pci.h"
#include "mm.h"
#include "proc.h"
#include "driver.h"
#include "klog.h"
#include "ipc.h"
#include "job.h"
#include "shell.h"
#include "vma.h"
#include "bootsrc.h"
#include "linux_abi.h"

/* ------------------------------------------------------------------ */
/* console / input / time wrappers                                    */
/* ------------------------------------------------------------------ */

/* A program started as a background job writes into the job's pipe instead
 * of the text console: that is what lets a windowed terminal show the
 * output of a process that is still running. */
static void api_write(const char *s) {
    int n = 0;
    if (s) while (s[n]) n++;
    if (n > 0 && job_write_out(s, n)) return;
    vga_write(s);
}
static void api_putc(char c) {
    char b[2];
    b[0] = c; b[1] = 0;
    if (job_write_out(b, 1)) return;
    vga_putc(c);
}
static void api_cls(void)            { vga_clear(); }

static int api_readline(char *buf, int max) {
    int j = job_self();
    if (!j) return kb_readline(buf, max);
    /* The job's process is the only one that can block here: the reader
     * wakes it up by pushing a line, and closing the input ends it. */
    return job_read_line(j, buf, max) < 0 ? 0 : 1;
}

static void api_time_str(char *out) {
    rtc_time_t t;
    rtc_read(&t);
    if (!out) return;
    /* YYYY-MM-DD HH:MM:SS */
    static const char *mon = "01 02 03 04 05 06 07 08 09 10 11 12";
    int y = t.year, mo = t.month, d = t.day;
    int h = t.hour, mi = t.minute, s = t.second;
    char b[24];
    int i = 0;
    b[i++] = (char)('0' + (y / 1000) % 10);
    b[i++] = (char)('0' + (y / 100) % 10);
    b[i++] = (char)('0' + (y / 10) % 10);
    b[i++] = (char)('0' + (y % 10));
    b[i++] = '-';
    b[i++] = (char)('0' + (mo / 10) % 10);
    b[i++] = (char)('0' + (mo % 10));
    b[i++] = '-';
    b[i++] = (char)('0' + (d / 10) % 10);
    b[i++] = (char)('0' + (d % 10));
    b[i++] = ' ';
    b[i++] = (char)('0' + (h / 10) % 10);
    b[i++] = (char)('0' + (h % 10));
    b[i++] = ':';
    b[i++] = (char)('0' + (mi / 10) % 10);
    b[i++] = (char)('0' + (mi % 10));
    b[i++] = ':';
    b[i++] = (char)('0' + (s / 10) % 10);
    b[i++] = (char)('0' + (s % 10));
    b[i++] = 0;
    for (i = 0; b[i]; i++) out[i] = b[i];
    out[i] = 0;
    (void)mon;
}

/* ------------------------------------------------------------------ */
/* filesystem wrappers                                                */
/* ------------------------------------------------------------------ */

static int api_fs_ready(void) { return fs_fs_ready(); }
static int api_ls(const char *p, ce_ls_cb cb, void *ud) {
    return fs_foreach(p, (fs_foreach_cb)cb, ud);
}
static int api_touch(const char *p) { return fs_touch(p); }
static int api_mkdir(const char *p) { return fs_mkdir(p); }
static int api_cat(const char *p, char *buf, int max) {
    return fs_read_text(p, buf, max);
}
static int api_save(const char *p, const char *data, uint32_t size) {
    return fs_write_text(p, data, size);
}

/* ------------------------------------------------------------------ */
/* first-fit + bump heap (512 KiB static pool).  The free list reuses
 * blocks released by api_free(); blocks not reused are bump-allocated from
 * a watermark.  exec() snapshots the watermark + free list before running a
 * child and restores it on return, so every block the child allocates is
 * recycled and cannot leak into / corrupt the caller's heap.              */
/* ------------------------------------------------------------------ */

#define HEAP_SIZE 0x80000u
typedef struct heap_hdr {
    uint32_t size;          /* usable bytes after this header */
    struct heap_hdr *next;  /* next free block */
} heap_hdr_t;

static uint8_t       heap_pool[HEAP_SIZE] __attribute__((aligned(16)));
static heap_hdr_t   *heap_free;
static uint32_t      heap_top;      /* watermark: first free bump offset */

static void heap_init(void) {
    heap_free = 0;
    heap_top = 0;
}

/* heap snapshot used by exec(): capture the free list head and watermark. */
typedef struct { heap_hdr_t *free; uint32_t top; } heap_snap_t;
static heap_snap_t heap_snapshot(void) {
    heap_snap_t s; s.free = heap_free; s.top = heap_top; return s;
}
/* roll the heap back to a snapshot: every block allocated after the
 * snapshot watermark is recycled; blocks the caller held before the
 * snapshot (below the watermark) are left untouched. */
static void heap_restore(heap_snap_t s) {
    if (s.top > HEAP_SIZE) s.top = HEAP_SIZE;
    heap_top = s.top;
    heap_hdr_t *h = (heap_hdr_t *)(heap_pool + s.top);
    uint32_t rest = HEAP_SIZE - s.top;
    h->size = (rest > sizeof(heap_hdr_t)) ? (rest - sizeof(heap_hdr_t)) : 0;
    h->next = 0;
    heap_free = h;
}

static void *api_alloc(uint32_t size) {
    if (size == 0) size = 1;
    size = (size + 7u) & ~7u;                       /* 8-byte align */
    heap_hdr_t **pp = &heap_free;
    while (*pp) {
        heap_hdr_t *h = *pp;
        if (h->size >= size) {
            if (h->size >= size + sizeof(heap_hdr_t) + 8) {
                heap_hdr_t *rest = (heap_hdr_t *)((uint8_t *)h + sizeof(heap_hdr_t) + size);
                rest->size = h->size - size - sizeof(heap_hdr_t);
                rest->next = h->next;
                *pp = rest;
                h->size = size;
            } else {
                *pp = h->next;
            }
            return (void *)((uint8_t *)h + sizeof(heap_hdr_t));
        }
        pp = &h->next;
    }
    /* no fitting free block: bump from the watermark */
    if (heap_top + sizeof(heap_hdr_t) + size > HEAP_SIZE) return 0;
    heap_hdr_t *h = (heap_hdr_t *)(heap_pool + heap_top);
    heap_top += sizeof(heap_hdr_t) + size;
    h->size = size;
    return (void *)((uint8_t *)h + sizeof(heap_hdr_t));
}

static void api_free(void *p) {
    if (!p) return;
    heap_hdr_t *h = (heap_hdr_t *)((uint8_t *)p - sizeof(heap_hdr_t));
    /* simple insertion at head (no coalescing: fine for CE apps) */
    h->next = heap_free;
    heap_free = h;
}

/* ------------------------------------------------------------------ */
/* exit: longjmp back to the shell                                    */
/* ------------------------------------------------------------------ */

static uint32_t ce_kernel_sp;
static uint32_t ce_result = 0;   /* CE program's return value (main ret /
                                    api_exit code); ce_run() returns it */
/* recovery point: api_exit() jumps back to ce_run's after_ce label after
   restoring the kernel ESP, so the normal ce_run epilogue runs (which also
   fixes registers clobbered by the CE program). */
static void *ce_ret_target;


static void api_exit(int code) {
    ce_result = (uint32_t)code;
    __asm__ volatile (
        "mov %0, %%esp\n\t"
        "jmp *%1\n\t"
        : : "m"(ce_kernel_sp), "m"(ce_ret_target)
        : "memory", "cc"
    );
}

/* ------------------------------------------------------------------ */
/* beginner-friendly helpers (robust: NULL-safe, bounds-checked)      */
/* ------------------------------------------------------------------ */

static void api_print_int(int v) {
    char b[16];
    int i = 0;
    unsigned int u;
    if (v < 0) { b[i++] = '-'; u = 0u - (unsigned int)v; }
    else       u = (unsigned int)v;
    if (u == 0) b[i++] = '0';
    while (u > 0) { b[i++] = (char)('0' + (u % 10)); u /= 10; }
    /* print through api_write(): a job's output must reach its pipe, not
     * the (invisible) text console behind the GUI */
    { char o[18]; int k = 0;
      while (i > 0) o[k++] = b[--i];
      o[k] = 0;
      api_write(o); }
}

static void api_print_hex(uint32_t v) {
    static const char *hex = "0123456789abcdef";
    char b[12];
    int i = 0, k;
    b[i++] = '0'; b[i++] = 'x';
    for (k = 7; k >= 0; k--) b[i++] = hex[(v >> (k * 4)) & 0xf];
    b[i] = 0;
    api_write(b);
}

static void api_set_fg(int c) {
    if (c < 0) c = 0;
    if (c > 15) c = 15;
    vga_set_fg(c);
}

static void api_delay(uint32_t ms) {
    /* Wait on scheduler ticks (10 ms each).  int 0x80 runs with IF=0, so
     * this must block/yield rather than spin: proc_sleep_ticks() marks the
     * current task BLOCKED and lets the timer tick advance it to READY.
     * A round-to-nearest-tick conversion keeps the historical 10 ms
     * granularity (ms=1..10 waits one tick). */
    if (ms == 0) return;
    uint32_t want = (ms + 9u) / 10u;
    if (want == 0) want = 1;
    proc_sleep_ticks((int)want);
}

static int api_atoi(const char *s) {
    int v = 0, neg = 0;
    if (!s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '-') { neg = 1; s++; }
    else if (*s == '+') s++;
    while (*s >= '0' && *s <= '9') {
        if (v > 214748364) return neg ? -2147483647 - 1 : 2147483647;
        v = v * 10 + (*s - '0');
        s++;
    }
    return neg ? -v : v;
}

static int api_strlen(const char *s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static int api_strcmp(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static void api_strcpy(char *d, const char *s) {
    if (!d) return;
    if (!s) { *d = 0; return; }
    while ((*d++ = *s++));
}

static int api_getch(void) {
    /* A job's process must not steal scancodes from the desktop that hosts
     * it; its input arrives through the job pipe (see api_readline). */
    if (job_self()) return 0;
    return kb_getkey();
}

static int api_file_exists(const char *p) {
    uint32_t c = 0, s = 0;
    if (!p || !*p) return 0;
    return fs_resolve_file(p, &c, &s) == 0 ? 1 : 0;
}

static int api_fsize(const char *p) {
    uint32_t c = 0, s = 0;
    if (!p || !*p) return -1;
    if (fs_resolve_file(p, &c, &s) != 0) return -1;
    return (int)s;
}

/* ------------------------------------------------------------------ */
/* networking wrappers                                                */
/* ------------------------------------------------------------------ */

static int api_net_init(void) { return net_init(); }
static int api_net_up(void)   { return net_up(); }
static int api_http_get(const char *url, char *buf, int max) {
    if (!url || !buf || max <= 0) return -1;
    return net_http_get(url, buf, max);
}
static int api_net_dns(const char *host, char *ip_out) {
    if (!host || !ip_out) return -1;
    uint8_t ip[4];
    if (net_dns_lookup(host, ip) != 0) return -1;
    char *o = ip_out;
    for (int i = 0; i < 4; i++) {
        int d = ip[i];
        char t[4]; int ti = 0;
        if (d == 0) t[ti++] = '0';
        while (d > 0) { t[ti++] = (char)('0' + d % 10); d /= 10; }
        while (ti > 0) *o++ = t[--ti];
        if (i < 3) *o++ = '.';
    }
    *o = 0;
    return 0;
}
static int api_net_udp_send(const char *ip, int port, const char *data, int len) {
    if (!ip || !data || len <= 0 || port <= 0 || port > 65535) return -1;
    return net_udp_send(ip, (uint16_t)port, (const uint8_t *)data, (uint32_t)len);
}
static int api_net_udp_recv(char *ip, int *port, char *buf, int max) {
    if (!buf || max <= 0) return -1;
    return net_udp_recv(ip, port, (uint8_t *)buf, max);
}
static int api_net_ping(const char *ip) { return net_ping(ip); }
static void api_net_ip(char *out) {
    if (!out) return;
    extern uint8_t net_our_ip[4];
    char t[4][4];
    for (int i = 0; i < 4; i++) {
        int n = 0, v = net_our_ip[i];
        if (v == 0) { t[i][n++] = '0'; }
        while (v > 0) { t[i][n++] = (char)('0' + v % 10); v /= 10; }
        t[i][n] = 0;
        for (int k = 0; k < n / 2; k++) { char c = t[i][k]; t[i][k] = t[i][n-1-k]; t[i][n-1-k] = c; }
    }
    for (int i = 0; i < 4; i++) {
        const char *s = t[i];
        while (*s) *out++ = *s++;
        if (i < 3) *out++ = '.';
    }
    *out = 0;
}

/* ------------------------------------------------------------------ */
/* CDE graphics / mouse / desktop core wrappers                       */
/* ------------------------------------------------------------------ */

static void api_gfx_clear(int color)                 { gfx_clear((uint8_t)color); }
static void api_gfx_pixel(int x, int y, int color)  { gfx_pixel(x, y, (uint8_t)color); }
static void api_gfx_line(int x0, int y0, int x1, int y1, int color) {
    gfx_line(x0, y0, x1, y1, (uint8_t)color);
}
static void api_gfx_rect(int x, int y, int w, int h, int color) {
    gfx_rect(x, y, w, h, (uint8_t)color);
}
static void api_gfx_fill_rect(int x, int y, int w, int h, int color) {
    gfx_fill_rect(x, y, w, h, (uint8_t)color);
}
static void api_gfx_circle(int cx, int cy, int r, int color) {
    gfx_circle(cx, cy, r, (uint8_t)color);
}
static void api_gfx_fill_circle(int cx, int cy, int r, int color) {
    gfx_fill_circle(cx, cy, r, (uint8_t)color);
}
static void api_gfx_text(int x, int y, int color, const char *s) {
    gfx_text(x, y, (uint8_t)color, s);
}

static int api_mouse_x(void)        { return mouse_x(); }
static int api_mouse_y(void)        { return mouse_y(); }
static int api_mouse_buttons(void)  { return mouse_buttons(); }

static int api_cde_enter(const char *title) {
    return cde_enter(title);
}
static void api_cde_exit(void) { cde_exit(); }
static int api_cde_button(int x, int y, int w, int h, const char *label, int tag) {
    return cde_add_button(x, y, w, h, label, tag);
}
static int api_cde_list(int x, int y, int w, int h, int tag) {
    return cde_add_list(x, y, w, h, tag);
}
static void api_cde_list_items(int id, const char **items, int n) {
    cde_list_items(id, items, n);
}
static int api_cde_poll_event(void *ev) {
    return cde_poll_event((cde_event_t *)ev);
}
static void api_cde_redraw(void) { cde_redraw(); }

/* ---- API 2.4 wrappers ---------------------------------------------- */

static int api_mouse_dx(void) { return mouse_dx(); }
static int api_mouse_dy(void) { return mouse_dy(); }
static int api_mouse_left_clicked(void) { return mouse_left_just_pressed(); }

static int api_gfx_text_width(const char *s) { return gfx_text_width(s); }
static int api_gfx_text_height(void) { return gfx_text_height(); }
static void api_gfx_hline(int x, int y, int w, int color) {
    gfx_hline(x, y, w, (uint8_t)color);
}
static void api_gfx_vline(int x, int y, int h, int color) {
    gfx_vline(x, y, h, (uint8_t)color);
}

static int api_cde_label(int x, int y, const char *text, int color) {
    return cde_add_label(x, y, text, color);
}
static int api_cde_checkbox(int x, int y, int w, int h,
                            const char *label, int checked, int tag) {
    return cde_add_check(x, y, w, h, label, checked, tag);
}
static int api_cde_checked(int id) { return cde_get_checked(id); }
static void api_cde_progress(int x, int y, int w, int h, int pct) {
    cde_progress(x, y, w, h, pct);
}

/* Append to a file, creating it when absent.  Reads the current content into
 * the CE heap, appends, writes back; bounded by the heap (512 KiB). */
static int api_append(const char *path, const char *data, int size) {
    if (!path || !*path || size < 0) return -1;
    uint32_t clus = 0, fsz = 0;
    int old = 0;
    if (fs_resolve_file(path, &clus, &fsz) == 0) old = (int)fsz;
    uint32_t total = (uint32_t)old + (uint32_t)size;
    if (total > 400u * 1024u) return -1;          /* heap-safe bound */
    char *buf = (char *)api_alloc(total ? total : 1);
    if (!buf) return -1;
    if (old > 0) {
        if (fs_read_text(path, buf, old + 1) < 0) { api_free(buf); return -1; }
    }
    for (int i = 0; i < size; i++) buf[old + i] = data ? data[i] : 0;
    int r = fs_write_text(path, buf, total);
    api_free(buf);
    return r;
}

static uint32_t api_rnd_state;

static int api_random(int max) {
    if (api_rnd_state == 0) {
        rtc_time_t t;
        rtc_read(&t);
        api_rnd_state = (uint32_t)(t.second + t.minute * 60 + t.hour * 3600 +
                                   t.day * 86400) | 1u;
    }
    api_rnd_state = api_rnd_state * 1664525u + 1013904223u;
    if (max <= 0) return (int)(api_rnd_state >> 1);
    return (int)((api_rnd_state >> 8) % (uint32_t)max);
}

static void api_reboot(void) {
    outb(0x64, 0xFE);                 /* 8042: pulse the CPU reset line */
    for (;;) __asm__ volatile ("cli; hlt");
}

/* ---- API 2.5: sockets + time --------------------------------------- */
static int api_sock_open(void) { return sock_open(); }
static int api_sock_connect(int fd, const char *host, int port) {
    return sock_connect(fd, host, port);
}
static int api_sock_send(int fd, const char *buf, int len) {
    return sock_send(fd, buf, len);
}
static int api_sock_recv(int fd, char *buf, int max) {
    return sock_recv(fd, buf, max);
}
static int api_sock_close(int fd) { return sock_close(fd); }
static uint32_t api_ticks(void) { return proc_ticks(); }

/* ---- API 2.6: windows + bitmaps -------------------------------------
 * All pointer arguments come from the caller's user pages; they are only
 * read by the kernel (never written), so no explicit copy-in is needed. */
static int  api_win_create(int x, int y, int cw, int ch,
                           const char *title, int tag) {
    return cde_win_create(x, y, cw, ch, title, tag);
}
static void api_win_close(int id)            { cde_win_close(id); }
static void api_win_move(int id, int x, int y) { cde_win_move(id, x, y); }
static void api_win_focus(int id)            { cde_win_focus(id); }
static int  api_win_begin(int id)            { return cde_win_begin(id); }
static void api_win_end(void)                { cde_win_end(); }
static int  api_win_count(void)              { return cde_win_count(); }
static void api_gfx_bitmap(int x, int y, int w, int h, const uint8_t *pix) {
    gfx_bitmap(x, y, w, h, pix);
}
static void api_gfx_flush(void)              { gfx_flush(); }

/* ---- API 2.7: modern CDE controls ---------------------------------- */
static int api_win_menubar(int win, const char *titles) {
    return cde_win_menubar(win, titles);
}
static int api_win_menu_item(int win, int menu, const char *label,
                             int tag, int flags) {
    return cde_win_menu_item(win, menu, label, tag, flags);
}
static void api_win_status(int win, const char *text) { cde_win_status(win, text); }
static int api_win_button(int win, int x, int y, int w, int h,
                          const char *label, int tag) {
    return cde_win_button(win, x, y, w, h, label, tag);
}
static int api_win_label(int win, int x, int y, const char *text, int color) {
    return cde_win_label(win, x, y, text, color);
}
static int api_win_check(int win, int x, int y, int w, int h,
                         const char *label, int checked, int tag) {
    return cde_win_check(win, x, y, w, h, label, checked, tag);
}
static int api_win_radio(int win, int x, int y, int w, int h,
                         const char *label, int checked, int tag) {
    return cde_win_radio(win, x, y, w, h, label, checked, tag);
}
static int api_win_edit(int win, int x, int y, int w, int h,
                        const char *text, int maxlen, int tag) {
    return cde_win_edit(win, x, y, w, h, text, maxlen, tag);
}
static int api_win_list(int win, int x, int y, int w, int h, int tag) {
    return cde_win_list(win, x, y, w, h, tag);
}
static int api_win_progress(int win, int x, int y, int w, int h, int pct) {
    return cde_win_progress(win, x, y, w, h, pct);
}
static void api_win_group(int win, int x, int y, int w, int h, const char *l) {
    cde_win_group(win, x, y, w, h, l);
}
static void api_win_progress_value(int id, int pct) {
    cde_win_progress_value(id, pct);
}
static int api_get_text(int id, char *buf, int max) {
    return cde_get_text(id, buf, max);
}
static void api_set_text(int id, const char *t) { cde_set_text(id, t); }
static void api_widget_style(int id, int style) { cde_widget_style(id, style); }
static void api_set_prompt(int id, const char *t) { cde_set_prompt(id, t); }
static void api_poweroff(void) { power_off(); }
static int api_guest_owns_input(void) { return cde_guest_owns_input(); }

/* API 2.16: fd / pipe / signals.  A CE handler pointer is a ring-3 address
 * and cannot be invoked from the PIT in ring 0, so fd_signal only accepts 0
 * (clear); real handlers are a kernel-side privilege for now. */
static int api_fd_open(const char *path)     { return ipc_open_file(path, 0); }
static int api_fd_close(int fd)              { return ipc_close(fd); }
static int api_fd_read(int fd, char *b, int n){ return ipc_read(fd, b, n); }
static int api_fd_write(int fd, const char *b, int n) { return ipc_write(fd, b, n); }
static int api_fd_dup2(int a, int b)         { return ipc_dup2(a, b); }
static int api_fd_pipe(int out[2])           { return ipc_pipe(out); }
static int api_fd_kill(int pid, int sig)     { return ipc_kill(pid, sig); }
static int api_fd_signal(int sig, void *h)   { return h ? -1 : (int)(uintptr_t)ipc_signal(sig, 0); }
/* fork is intercepted in syscall.c before the generic table dispatch;
 * this slot only exists so the stub page builds a trampoline for index. */
static int api_fork_placeholder(void)        { return -1; }

/* API 2.18: driver model.  Registering binds the driver to the calling
 * process; the port helpers then work only for that process. */
static int api_drv_register(const char *name, int kind, int io_base, int io_count) {
    return driver_register_user(name, kind, io_base, io_count);
}
static int api_drv_outb(int port, int val) {
    return driver_port_out(proc_current_pid(), port, val, 8);
}
static int api_drv_inb(int port) {
    int v = -1;
    if (driver_port_in(proc_current_pid(), port, 8, &v) != 0) return -1;
    return v;
}

/* API 2.19: threads.  The entry pointer is a ring-3 address; the thread
 * shares our page directory, so it is valid as-is. */
static int api_thread_create(void *entry, void *arg) {
    return proc_thread_create((uint32_t)entry, (uint32_t)arg);
}
static int api_thread_join(int tid) {
    return proc_wait(tid);
}

/* API 2.20: the rest of the driver API.  User pointers are valid here
 * because a syscall runs with the caller's CR3, which is how fd_read and
 * friends already copy into program buffers. */
static int api_drv_list(int index, char *name, int cap) {
    const drv_ent_t *d = driver_at(index);
    if (!d || !name || cap < 2) return 0;
    int i = 0;
    while (d->name[i] && i < cap - 1) { name[i] = d->name[i]; i++; }
    name[i] = 0;
    return 1;
}
static int api_drv_info(const char *name, int *kind, int *owner,
                        int *io_base, int *io_count) {
    return driver_info(name, kind, owner, io_base, io_count);
}
static int api_drv_unregister(const char *name) {
    return driver_unregister_owned(name, proc_current_pid());
}
static int api_drv_out(int port, int val, int width) {
    return driver_port_out(proc_current_pid(), port, val, width);
}
static int api_drv_in(int port, int width) {
    int v = 0;
    if (driver_port_in(proc_current_pid(), port, width, &v) != 0) return -1;
    return v;
}

/* API 2.21: device data channels. */
static int api_drv_attach(const char *name) {
    return driver_dev_attach(name) >= 0 ? 0 : -1;
}
static int api_drv_push(const char *name, const void *buf, int n) {
    return driver_dev_push(name, buf, n);
}
static int api_drv_pull(const char *name, void *buf, int n) {
    return driver_dev_pull(name, buf, n);
}

/* API 2.22: interrupts and idle sleep. */
static int api_drv_irq_claim(int irq)   { return driver_irq_claim(irq); }
static int api_drv_irq_poll(int irq)    { return driver_irq_poll(irq); }
static int api_drv_irq_release(int irq) { return driver_irq_release(irq); }
static void api_sleep_ticks(int n)      { proc_sleep_ticks(n); }

/* API 2.23: user-mode hardware driver primitives.  These let a .ce own a
 * PCI device directly: config space, an uncacheable MMIO window and the
 * physical address of a user buffer for bus-master DMA. */
static int api_pci_conf_read(int bus, int dev, int fn, int off) {
    return (int)pci_cfg_read((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, (uint8_t)off);
}
static void api_pci_conf_write(int bus, int dev, int fn, int off, int val) {
    pci_cfg_write((uint8_t)bus, (uint8_t)dev, (uint8_t)fn, (uint8_t)off, (uint32_t)val);
}
static unsigned int api_mmio_map(unsigned int phys, int size) {
    uint32_t pd = paging_current_pd();
    return paging_map_user_mmio(pd, phys & 0xFFFFF000u,
                                ((uint32_t)size + 0xFFFu) & 0xFFFFF000u);
}
static unsigned int api_virt_to_phys(void *ptr) {
    return paging_virt_to_phys(paging_current_pd(), (uint32_t)ptr);
}

/* API 2.25: physically-contiguous DMA memory for a user-mode driver.
 *
 * proc_user_alloc() hands out one page at a time, each with its own private
 * mapping, so a CE buffer of any size is scattered across physical memory.
 * That is fine for a CPU buffer and fatal for a device that takes a single
 * base address -- the ES1371 has exactly one programme register for its
 * playback ring.  This hands back a window onto one contiguous arena
 * instead.
 *
 * A static arena rather than kmalloc(): the kernel is identity-mapped, so a
 * static array's address IS its physical address, and nothing has to be
 * freed.  Re-running the player simply re-maps the same pages at the same
 * user VA, so repeated runs cannot leak the window.  One CE at a time uses
 * it, which is all the ABI needs (a second instance would re-map, not share). */
#define CE_DMA_ARENA_SIZE (64u * 1024u)
static uint8_t ce_dma_arena[CE_DMA_ARENA_SIZE] __attribute__((aligned(4096)));

static unsigned int api_dma_alloc(int size) {
    uint32_t need;
    if (size <= 0) return 0;
    need = ((uint32_t)size + 0xFFFu) & ~0xFFFu;
    if (need > CE_DMA_ARENA_SIZE) return 0;
    return paging_map_user_dma(paging_current_pd(),
                               (uint32_t)(uintptr_t)ce_dma_arena, need);
}

/* API 2.26: helpers for desktop file icons and /dev volumes. */
static void api_desk_clear(void) { cde_desk_clear(); }
static int  api_fs_chdir(const char *p) { return fs_chdir(p); }
static void api_fs_volume_name(char *out, int max) {
    if (!out || max <= 0) return;
    const char *v = fs_volume_name();
    int i = 0;
    if (v) while (v[i] && i < max - 1) { out[i] = v[i]; i++; }
    out[i] = 0;
}

/* API 2.27: demand-paged anonymous memory + protection (N3). */
static unsigned int api_mmap(unsigned int addr, unsigned int len,
                             int prot, int flags) {
    int owner = proc_mem_owner(proc_current_pid());
    return vma_mmap(owner, addr, len, prot, flags);
}
static int api_munmap(unsigned int addr, unsigned int len) {
    int owner = proc_mem_owner(proc_current_pid());
    return vma_munmap(owner, addr, len);
}
static int api_mprotect(unsigned int addr, unsigned int len, int prot) {
    int owner = proc_mem_owner(proc_current_pid());
    return vma_mprotect(owner, addr, len, prot);
}

/* API 2.28: program lookup / env / boot medium / rich Start menu */
static int api_fs_which(const char *name, char *out, int max) {
    if (!out || max <= 0) return -1;
    return fs_which(name, out, max);
}
static int api_env_get(const char *name, char *out, int max) {
    if (!out || max <= 0) return -1;
    const char *v = name ? shell_env_get(name) : 0;
    if (!v) { out[0] = 0; return -1; }
    int i = 0;
    while (v[i] && i < max - 1) { out[i] = v[i]; i++; }
    out[i] = 0;
    return i;
}
static int api_boot_medium(void) { return boot_medium(); }
static int api_start_item_icon(const char *label, int tag, int icon, int flags) {
    return cde_start_item_icon(label, tag, icon, flags);
}
static int api_start_side_item(const char *label, int tag, int icon, int flags) {
    return cde_start_side_item(label, tag, icon, flags);
}
static void api_start_user(const char *name) { cde_start_user(name); }
static void api_start_shutdown(const char *label, int tag) {
    cde_start_shutdown(label, tag);
}
static void api_start_programs(const char *label, int tag) {
    cde_start_programs(label, tag);
}
static void api_start_search(const char *hint) { cde_start_search(hint); }
/* API 2.29: pinned taskbar launchers */
static void api_taskbar_clear(void) { cde_taskbar_clear(); }
static int api_taskbar_item(const char *label, int tag, int icon) {
    return cde_taskbar_item(label, tag, icon);
}
/* API 2.30 (S0): Linux syscall gateway.  exit/exit_group need the trap
 * frame, so those are intercepted in syscall_dispatch via linux_syscall_gate;
 * this wrapper handles every other nr. */
static int api_ce_syscall(int nr, void *args) {
    return linux_syscall(nr, (uint32_t *)args);
}

/* API 2.24: streamed file reads for user-mode drivers.  The editor-view
 * fd_open/fd_read path is capped at FS_BUFFER_MAX (128 KB) and has no seek
 * offset, so a self-contained player cannot read a real MP3 that way.  These
 * expose the same raw FAT32 cluster-chain reader the kernel audio player
 * uses (audio_dec.c): resolve once, then walk the chain sequentially.
 * Handles are per-process so two CEs cannot clobber each other's cursor. */
#define CE_STREAM_MAX 4
typedef struct {
    int      used;
    int      owner;
    uint32_t first_clus, cur_clus, size, pos, cur_index, clus_size;
    uint8_t *clus_buf;
} ce_stream_t;
static ce_stream_t ce_streams[CE_STREAM_MAX];

static int api_stream_open(const char *path) {
    int pid = proc_current_pid();
    int i;
    uint32_t clus = 0, size = 0, csz;
    uint8_t *buf;
    if (pid < 0 || pid >= PROC_MAX || !path || !*path) return -1;
    if (fs_ensure_mounted() != 1) return -1;
    if (fs_resolve_file(path, &clus, &size) != 0) return -1;
    if (clus < 2 || !size) return -1;
    csz = fat_cluster_size();
    if (!csz || csz > 65536u) return -1;
    for (i = 0; i < CE_STREAM_MAX; i++)
        if (!ce_streams[i].used) break;
    if (i >= CE_STREAM_MAX) return -1;
    buf = (uint8_t *)kmalloc(csz);
    if (!buf) return -1;
    if (fat_read_cluster(clus, buf) != 0) { kfree(buf); return -1; }
    ce_streams[i].used = 1;
    ce_streams[i].owner = pid;
    ce_streams[i].first_clus = ce_streams[i].cur_clus = clus;
    ce_streams[i].size = size;
    ce_streams[i].pos = 0;
    ce_streams[i].cur_index = 0;
    ce_streams[i].clus_size = csz;
    ce_streams[i].clus_buf = buf;
    return i;
}
static int api_stream_size(int h) {
    if (h < 0 || h >= CE_STREAM_MAX || !ce_streams[h].used) return -1;
    if (ce_streams[h].owner != proc_current_pid()) return -1;
    return (int)ce_streams[h].size;
}
static int api_stream_read(int h, void *dst, int len) {
    ce_stream_t *s;
    uint8_t *out = (uint8_t *)dst;
    int got = 0;
    if (h < 0 || h >= CE_STREAM_MAX) return -1;
    s = &ce_streams[h];
    if (!s->used || s->owner != proc_current_pid() || !out || len < 1) return -1;
    while (got < len && s->pos < s->size) {
        uint32_t idx = s->pos / s->clus_size;
        uint32_t off = s->pos % s->clus_size;
        uint32_t n = s->clus_size - off;
        if (n > (uint32_t)(len - got)) n = (uint32_t)(len - got);
        if (s->pos + n > s->size) n = s->size - s->pos;
        if (idx != s->cur_index) {
            uint32_t k;
            if (idx < s->cur_index) return got ? got : -1;  /* sequential only */
            for (k = s->cur_index; k < idx; k++) {
                s->cur_clus = fat_get(s->cur_clus);
                if (s->cur_clus < 2 || s->cur_clus >= 0x0FFFFFF8u)
                    return got ? got : -1;
            }
            s->cur_index = idx;
            if (fat_read_cluster(s->cur_clus, s->clus_buf) != 0)
                return got ? got : -1;
        }
        {
            uint32_t i;
            for (i = 0; i < n; i++) out[got + (int)i] = s->clus_buf[off + i];
        }
        got += (int)n;
        s->pos += n;
    }
    return got;
}
static void api_stream_close(int h) {
    if (h < 0 || h >= CE_STREAM_MAX || !ce_streams[h].used) return;
    if (ce_streams[h].owner != proc_current_pid()) return;
    kfree(ce_streams[h].clus_buf);
    ce_streams[h].used = 0;
    ce_streams[h].clus_buf = 0;
}
static int api_focused_widget(void) { return cde_focused_widget(); }
static int api_win_resize(int id, int cw, int ch) { return cde_win_resize(id, cw, ch); }
static int api_win_maximize(int id) { return cde_win_maximize(id); }
static int api_win_minimize(int id) { return cde_win_minimize(id); }
static int api_win_is_maximized(int id) { return cde_win_is_maximized(id); }
static int api_win_is_minimized(int id) { return cde_win_is_minimized(id); }

/* API 2.8: desktop shell */
static void api_desktop_color(int c) { cde_desktop_color(c); }
static int api_desk_icon(int x, int y, int kind, const char *label, int tag) {
    return cde_desk_icon(x, y, kind, label, tag);
}
static int api_start_button(const char *label) { return cde_start_button(label); }
static void api_start_clear(void) { cde_start_clear(); }
static int api_start_item(const char *label, int tag, int flags) {
    return cde_start_item(label, tag, flags);
}
static int api_focused_win(void) { return cde_focused_win(); }
static void api_list_select(int id, int idx) { cde_list_select(id, idx); }
static void api_focus_widget(int id) { cde_focus_widget(id); }
static void api_list_scroll(int id, int top) { cde_list_scroll(id, top); }

/* ---- API 2.9: filesystem operations for the desktop terminal ---- */
static int  api_fs_rm(const char *p, int recursive) { return fs_remove(p, recursive); }
static int  api_fs_cp(const char *s, const char *d) { return fs_copy(s, d); }
static void api_fs_statfs(uint32_t *t, uint32_t *f) { fs_statfs(t, f, 0); }
static void api_fs_pwd(char *out, int max) { fs_pwd(out, max); }

/* API 2.10: run one real shell command with its console output captured.
 * The GUI terminal is a ring-3 CE app running while mode 13h is active, so
 * the text framebuffer is not on screen.  Capture redirects every
 * vga_write() into the caller's buffer and disables the pager; the command
 * still executes the very same shell_exec_line() the text console uses. */
/* The capture buffer must live in KERNEL .bss, never in the caller's bss.
 * A nested "run FILE.ce" swaps the whole CE_LOAD_BASE area for the child's
 * image; if cap_buf pointed into the caller's image, any vga_write() from
 * the child would scribble over the child's own code (page fault at
 * eip ~0x02000220).  Capture here, copy to the app only after the nested
 * program has restored the caller's image. */
static char sys_shell_buf[4096];

/* The capture buffer is a single kernel array, so two terminals running a
 * command at the same time would mix their output (and one's capture_end()
 * would unbalance the other).  Serialise the whole operation: a second
 * caller sleeps on the PIT until the first one is done. */
static volatile int sys_shell_busy;

static int api_sys_shell(const char *cwd, const char *line,
                         char *out, int max) {
    if (!out || max <= 0 || !line) return 0;

    for (;;) {
        uint32_t fl = irq_save();
        if (!sys_shell_busy) { sys_shell_busy = 1; irq_restore(fl); break; }
        irq_restore(fl);
        __asm__ volatile ("sti; hlt; cli");
    }

    uint8_t saved_fg = vga_get_fg();
    if (cwd && *cwd) fs_chdir(cwd);   /* keep the kernel cwd in sync */
    vga_capture_begin(sys_shell_buf, (int)sizeof(sys_shell_buf));
    shell_exec_line(line, 1);
    int n = vga_capture_end();
    sys_shell_busy = 0;
    vga_set_fg(saved_fg);
    if (n >= max) n = max - 1;
    sys_shell_buf[n] = 0;
    for (int i = 0; i <= n; i++) out[i] = sys_shell_buf[i];
    return n;
}

/* ---- API 2.11 wrappers: wheel + preferences ------------------------ */
static int  api_mouse_wheel(void) { return mouse_wheel(); }
static void api_mouse_set_speed(int num, int den) { mouse_set_speed(num, den); }
static void api_set_wheel_lines(int n) { cde_set_wheel_lines(n); }
static int  api_get_wheel_lines(void) { return cde_get_wheel_lines(); }
static void api_set_taskbar_fold(int m) { cde_set_taskbar_fold(m); }
static int  api_get_taskbar_fold(void) { return cde_get_taskbar_fold(); }
static void api_set_desk_color(int c) { cde_desktop_color(c); }
static int  api_get_desk_color(void) { return cde_get_desktop_color(); }
static int  api_set_resolution(int s) { return cde_set_resolution(s); }
static int  api_get_resolution(void) { return cde_get_resolution(); }
static int  api_win_by_index(int i) { return cde_win_by_index(i); }
static int  api_wins_open_count(void) { return cde_wins_open_count(); }
static void api_set_checked(int id, int v) { cde_set_checked(id, v); }

/* ---- API 2.12: rename, program kind, context menus, guest windows ---- */
static int  api_fs_rename(const char *s, const char *d) { return fs_rename(s, d); }
static int  api_fs_ce_kind(const char *p) { return fs_ce_kind(p); }
static int  api_popup_start(int x, int y) { return cde_popup_start(x, y); }
static int  api_popup_item(const char *l, int t, int f) { return cde_popup_item(l, t, f); }
static void api_popup_show(void) { cde_popup_show(); }
static void api_popup_close(void) { cde_popup_close(); }
static int  api_sub_guest_begin(int cw, int ch, const char *t) {
    return cde_guest_begin(cw, ch, t);
}
static void api_sub_guest_end(void) { cde_guest_end(); }
static int  api_sub_guest_active(void) { return cde_guest_active(); }
static void api_sub_guest_pan(int dx, int dy) { cde_guest_pan(dx, dy); }
static void api_win_title(int id, const char *t) { cde_win_title(id, t); }

/* ---- API 2.13: background jobs -------------------------------------
 *
 * A windowed shell cannot call sys_shell() for a slow command: sys_shell()
 * runs the command to completion on the caller's stack, so the window would
 * stop repainting and stop answering the mouse.  These calls start the work
 * in its own process and hand back an id the event loop polls instead.
 */
static int api_job_start(const char *cwd, const char *path, const char *args) {
    return job_spawn(cwd, path, args);
}
static int api_job_shell(const char *cwd, const char *line) {
    /* /bin/sh.ce is a four-line worker: it runs one shell command line and
     * copies the captured console output into its job pipe. */
    return job_spawn_two(cwd, "/bin/sh.ce", cwd ? cwd : "", line ? line : "");
}
static int api_job_read(int id, char *buf, int cap) {
    return job_read_out(id, buf, cap);
}
static int api_job_write(int id, const char *buf, int n) {
    return job_push_in(id, buf, n);
}
static int api_job_state(int id) { return job_state(id); }
static int api_job_exit(int id)  { return job_exit_code(id); }
static void api_job_close(int id) { job_close(id); }

/* ------------------------------------------------------------------ */
/* the API table                                                      */
/* ------------------------------------------------------------------ */

static int ce_run_ex(const char *path, int argc, char **argv, uint32_t stack_sp);
int ce_exec_nested(const char *path, int argc, char **argv);

static catos_api_t ce_api = {
    api_write, api_putc, api_cls,
    api_readline,
    api_time_str,
    api_fs_ready, api_ls, api_touch, api_mkdir, api_cat, api_save,
    api_alloc, api_free,
    api_exit,
    api_print_int, api_print_hex, api_set_fg, api_delay,
    api_atoi, api_strlen, api_strcmp, api_strcpy, api_getch,
    api_file_exists, api_fsize,
    api_net_init, api_net_up, api_http_get,
    api_net_dns, api_net_udp_send, api_net_udp_recv, api_net_ping, api_net_ip,
    ce_exec_nested,
    api_gfx_clear, api_gfx_pixel, api_gfx_line, api_gfx_rect, api_gfx_fill_rect,
    api_gfx_circle, api_gfx_fill_circle, api_gfx_text,
    api_mouse_x, api_mouse_y, api_mouse_buttons,
    api_cde_enter, api_cde_exit, api_cde_button, api_cde_list, api_cde_list_items,
    api_cde_poll_event, api_cde_redraw,
    /* API 2.4 */
    api_mouse_dx, api_mouse_dy, api_mouse_left_clicked,
    api_gfx_text_width, api_gfx_text_height, api_gfx_hline, api_gfx_vline,
    api_cde_label, api_cde_checkbox, api_cde_checked, api_cde_progress,
    api_append, api_random, api_reboot,
    /* API 2.5 */
    api_sock_open, api_sock_connect, api_sock_send, api_sock_recv,
    api_sock_close, api_ticks,
    /* API 2.6 */
    api_win_create, api_win_close, api_win_move, api_win_focus,
    api_win_begin, api_win_end, api_win_count,
    api_gfx_bitmap, api_gfx_flush,
    /* API 2.7: modern CDE controls + window chrome */
    api_win_menubar, api_win_menu_item, api_win_status,
    api_win_button, api_win_label, api_win_check, api_win_radio,
    api_win_edit, api_win_list, api_win_progress, api_win_group,
    api_win_progress_value, api_get_text, api_set_text, api_focused_widget,
    api_win_resize, api_win_maximize, api_win_minimize,
    api_win_is_maximized, api_win_is_minimized,
    /* API 2.8: desktop shell */
    api_desktop_color, api_desk_icon, api_start_button,
    api_start_clear, api_start_item, api_focused_win, api_list_select,
    api_focus_widget, api_list_scroll,
    /* API 2.9 */
    api_fs_rm, api_fs_cp, api_fs_statfs, api_fs_pwd,
    /* API 2.10 */
    api_sys_shell,
    /* API 2.11: wheel + preferences */
    api_mouse_wheel, api_mouse_set_speed,
    api_set_wheel_lines, api_get_wheel_lines,
    api_set_taskbar_fold, api_get_taskbar_fold,
    api_set_desk_color, api_get_desk_color,
    api_set_resolution, api_get_resolution,
    api_win_by_index, api_wins_open_count, api_set_checked,
    /* API 2.12: rename, program kind, context menus, hosted guest programs */
    api_fs_rename, api_fs_ce_kind,
    api_popup_start, api_popup_item, api_popup_show, api_popup_close,
    api_sub_guest_begin, api_sub_guest_end,
    api_sub_guest_active, api_sub_guest_pan,
    api_win_title,
    /* API 2.13: background jobs */
    api_job_start, api_job_shell, api_job_read, api_job_write,
    api_job_state, api_job_exit, api_job_close,
    /* API 2.14: widget look + real power off */
    api_widget_style, api_set_prompt, api_poweroff,
    /* API 2.15: guest input ownership */
    api_guest_owns_input,
    /* API 2.16: fd / pipe / signals */
    api_fd_open, api_fd_close, api_fd_read, api_fd_write,
    api_fd_dup2, api_fd_pipe, api_fd_kill, api_fd_signal,
    /* API 2.17: fork */
    api_fork_placeholder,
    /* API 2.18: driver model */
    api_drv_register, api_drv_outb, api_drv_inb,
    /* API 2.19: user threads */
    api_thread_create, api_thread_join,
    /* API 2.20: full driver API */
    api_drv_list, api_drv_info, api_drv_unregister, api_drv_out, api_drv_in,
    /* API 2.21: device data channels */
    api_drv_attach, api_drv_push, api_drv_pull,
    /* API 2.22: interrupts + sleeping */
    api_drv_irq_claim, api_drv_irq_poll, api_drv_irq_release, api_sleep_ticks,
    /* API 2.23: user-mode hardware driver primitives */
    api_pci_conf_read, api_pci_conf_write, api_mmio_map, api_virt_to_phys,
    /* API 2.24: streamed file reads (large files, sequential) */
    api_stream_open, api_stream_size, api_stream_read, api_stream_close,
    /* API 2.25: physically-contiguous DMA buffer (single-base-address devices) */
    api_dma_alloc,
    /* API 2.26: desktop icon refresh + volume navigation */
    api_desk_clear, api_fs_chdir, api_fs_volume_name,
    /* API 2.27: demand-paged anonymous memory */
    api_mmap, api_munmap, api_mprotect,
    /* API 2.28: lookup/env/boot medium/rich Start menu */
    api_fs_which, api_env_get, api_boot_medium,
    api_start_item_icon, api_start_side_item, api_start_user,
    api_start_shutdown, api_start_programs, api_start_search,
    /* API 2.29: pinned taskbar launchers */
    api_taskbar_clear, api_taskbar_item,
    /* API 2.30 (S0): Linux syscall gateway */
    api_ce_syscall
};

/* Runtime view of the table for the ring-3 trampoline builder.  Every
 * member is a function pointer, so the struct is an array of pointers. */
/* If this line fails, include/ce.h and extapp/ce_abi.h have drifted apart.
 * They describe the same table from two sides, and a mismatch does NOT fail
 * at runtime with an error: the .ce just gets -1 from a slot that does not
 * exist.  Fail the build instead. */
typedef char ce_api_slot_check[
    (sizeof(catos_api_t) / sizeof(void *)) == CE_API_SLOTS ? 1 : -1];

void *ce_api_fn(int index) {
    if (index < 0 || index >= ce_api_count()) return 0;
    return ((void **)&ce_api)[index];
}
int ce_api_count(void) {
    return (int)(sizeof(ce_api) / sizeof(void *));
}

/* ------------------------------------------------------------------ */
/* loader                                                             */
/* ------------------------------------------------------------------ */

/* Per-program stack.  The old 8 KiB cap was too small for deep recursion,
 * large stack buffers and sizable local arrays, so it is removed: the main
 * program gets a large static kernel-owned stack, and each exec() child gets
 * its own heap-allocated stack.  These are generous default sizes rather
 * than a tight limit; the 512 KiB heap bounds how many nested children fit
 * at one time. */
#define CE_MAIN_STACK_SIZE  (128u * 1024u)
#define CE_CHILD_STACK_SIZE (64u * 1024u)
static uint8_t ce_stack[CE_MAIN_STACK_SIZE] __attribute__((aligned(16)));

/* CE programs all link against the single CE_LOAD_BASE.  When a program
 * calls api_exec(), the child is loaded over the same address, so the
 * caller's image+bss is preserved in a per-level scratch buffer first and
 * copied back before the child's exit code is returned.  A separate buffer
 * per nesting level keeps an inner exec() from overwriting the outer
 * caller's backup (which a single shared buffer would do on deep chains). */
#define CE_MAX_TOTAL (CE_MAX_IMAGE + CE_MAX_BSS)     /* 768 KiB */
#define CE_NEST_MAX  4                               /* max concurrent exec levels */
static uint8_t  ce_save[CE_NEST_MAX][CE_MAX_TOTAL] __attribute__((aligned(16)));
static int      ce_save_depth;                       /* current exec nesting level */
static uint32_t ce_loaded_size;   /* img+bss of the program in CE_LOAD_BASE */

void ce_init(void) {
    heap_init();
    ce_save_depth = 0;
}

static void memz(void *d, uint32_t n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = 0;
}

static void memmove_(void *d, const void *s, uint32_t n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    if (dp < sp) {
        while (n--) *dp++ = *sp++;
    } else {
        dp += n; sp += n;
        while (n--) *--dp = *--sp;
    }
}

static void ce_call(uint32_t sp, int argc, char **argv) {
    /* Kernel ESP is saved in the memory variable ce_kernel_sp, never in a
       register: the CE program may freely clobber every register (it runs
       on its own stack with cdecl), so on return we reload ESP from memory.
       %edx holds the CE stack top, %ecx the CE entry address, %eax argc,
       %ebx argv (distinct fixed registers, no overlap possible).  The two
       arguments are pushed so that a cdecl ce_main(argc, argv) sees them;
       a legacy ce_main(void) simply ignores them (ESP is restored anyway).
       The CE program's return value (in %eax after `call`) is captured into
       ce_result. */
    __asm__ volatile (
        "mov %%esp, %0\n\t"
        "mov %2, %%esp\n\t"
        "mov %4, %%eax\n\t"
        "push %%ebx\n\t"
        "push %%eax\n\t"
        "call *%%ecx\n\t"
        "mov %%eax, %1\n\t"
        "mov %0, %%esp\n\t"
        : "+m"(ce_kernel_sp), "=m"(ce_result)
        : "d"(sp), "c"(CE_LOAD_BASE), "r"((uint32_t)argc), "b"((uint32_t)argv)
        : "memory", "cc", "eax"
    );
}

/* kernel-owned buffer holding the command line the CE app may read via
 * its ce_main(int argc, char **argv) parameters */
#define CE_ARGC_MAX   32
#define CE_ARGBUF_MAX 2048
static char  ce_argbuf[CE_ARGBUF_MAX];
static char *ce_argv[CE_ARGC_MAX];

static int ce_run_ex(const char *path, int argc, char **argv, uint32_t stack_sp);

int ce_run_ring0(const char *path, int argc, char **argv) {
    return ce_run_ex(path, argc, argv, (uint32_t)ce_stack + CE_MAIN_STACK_SIZE);
}

/* Public entry point: with paging up, every program runs in its own ring-3
 * address space (a fault kills only that process).  Without it -- or if the
 * process table is full -- fall back to the historical ring-0 path. */
int ce_run(const char *path, int argc, char **argv) {
    if (paging_enabled() && proc_ready()) {
        /* L2: dispatch by magic -- CE01 vs ELF32 (Linux ABI). */
        uint32_t clus = 0, fsz = 0;
        if (path && fs_resolve_file(path, &clus, &fsz) == 0 && fsz >= 4) {
            char magic[8];
            if (fat_read_file(clus, 4, magic) == 0 &&
                (uint8_t)magic[0] == 0x7f && magic[1] == 'E' &&
                magic[2] == 'L' && magic[3] == 'F') {
                int pid = proc_spawn_elf(path, argc, argv);
                if (pid < 0) return pid;
                return proc_wait(pid);
            }
        }
        int pid = proc_spawn(path, argc, argv);
        if (pid < 0) return pid;            /* propagate the loader error */
        return proc_wait(pid);
    }
    return ce_run_ring0(path, argc, argv);
}

/* GUI-terminal `run`: an independent ring-3 process, never a nested exec.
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

/* exec support: run a CE program on a freshly allocated per-level stack,
 * capture its exit code, and fully isolate the child from the caller.
 *
 * Isolation performed before/after the child runs:
 *   - caller image + bss at CE_LOAD_BASE are preserved in this level's save
 *     buffer and copied back on return (the child loads over the same
 *     address); a distinct buffer per nesting level prevents an inner exec
 *     from clobbering the outer caller's backup;
 *   - the heap is snapshotted and restored, so every block the child
 *     allocates is recycled and cannot leak into or corrupt the caller;
 *   - the caller's argv snapshot and kernel-ESP / ret-target are saved and
 *     restored so the caller keeps its arguments and a later api_exit() from
 *     the outer program still lands correctly. */
int ce_exec_nested(const char *path, int argc, char **argv) {
    if (!path || !*path) return -1;

    /* refuse once the per-level save buffers are exhausted */
    int d = ce_save_depth;
    if (d >= CE_NEST_MAX) return -1;

    uint32_t saved_sp   = ce_kernel_sp;
    void    *saved_ret  = ce_ret_target;
    uint32_t sz = ce_loaded_size;
    if (sz > sizeof(ce_save[0])) sz = sizeof(ce_save[0]);

    heap_snap_t heap_snap = heap_snapshot();

    /* The command-line snapshot (ce_argbuf/ce_argv) is a single global area
     * reused by ce_run_ex.  The child overwrites it, so preserve the caller's
     * snapshot and restore it on return; otherwise the caller would see the
     * child's arguments after exec() when it reads argv again. */
    char  saved_argbuf[CE_ARGBUF_MAX];
    char *saved_argv[CE_ARGC_MAX];
    memmove_(saved_argbuf, ce_argbuf, CE_ARGBUF_MAX);
    for (int i = 0; i < CE_ARGC_MAX; i++) saved_argv[i] = ce_argv[i];

    ce_save_depth++;
    uint8_t *sv = ce_save[d];

    /* preserve the caller's image + bss before the child overwrites the base */
    if (sz) {
        uint8_t *src = (uint8_t *)CE_LOAD_BASE;
        for (uint32_t i = 0; i < sz; i++) sv[i] = src[i];
    }

    uint8_t *stk = (uint8_t *)api_alloc(CE_CHILD_STACK_SIZE);
    if (!stk) {
        /* no stack: the child never ran, the image was not overwritten */
        heap_restore(heap_snap);
        memmove_(ce_argbuf, saved_argbuf, CE_ARGBUF_MAX);
        for (int i = 0; i < CE_ARGC_MAX; i++) ce_argv[i] = saved_argv[i];
        ce_save_depth--;
        ce_kernel_sp  = saved_sp;
        ce_ret_target = saved_ret;
        return -1;
    }

    int rc = ce_run_ex(path, argc, argv, (uint32_t)stk + CE_CHILD_STACK_SIZE);
    api_free(stk);

    /* recycle every heap block the child allocated; caller blocks survive */
    heap_restore(heap_snap);

    if (sz) {
        uint8_t *dst = (uint8_t *)CE_LOAD_BASE;
        for (uint32_t i = 0; i < sz; i++) dst[i] = sv[i];
        ce_loaded_size = sz;
    }
    memmove_(ce_argbuf, saved_argbuf, CE_ARGBUF_MAX);
    for (int i = 0; i < CE_ARGC_MAX; i++) ce_argv[i] = saved_argv[i];
    ce_save_depth--;
    ce_kernel_sp  = saved_sp;
    ce_ret_target = saved_ret;
    return rc;
}

int ce_run_ex(const char *path, int argc, char **argv, uint32_t stack_sp) {
    uint32_t clus = 0, size = 0;
    if (!path || !*path) return -1;

    if (fs_resolve_file(path, &clus, &size) != 0) {
        return -1;
    }

    if (size < sizeof(ce_header_t) || size > CE_MAX_IMAGE + sizeof(ce_header_t)) {
        return -1;
    }

    /* copy the command line into a kernel-owned area the app can read.
     * Do this BEFORE loading the new image: the caller's argument strings
     * may live inside the image we are about to overwrite at CE_LOAD_BASE
     * (a CE program calling exec() with strings from its own .rodata), so
     * snapshot them first. */
    int an = argc;
    if (an > CE_ARGC_MAX - 1) an = CE_ARGC_MAX - 1;
    char *dst = ce_argbuf;
    int left = CE_ARGBUF_MAX;
    for (int i = 0; i < an && left > 0; i++) {
        ce_argv[i] = dst;
        const char *s = (argv && argv[i]) ? argv[i] : "";
        while (*s && left > 1) { *dst++ = *s++; left--; }
        *dst++ = 0; left--;
    }
    ce_argv[an] = 0;

    /* read the whole .ce file into the load area */
    if (fat_read_file(clus, size, (char *)CE_LOAD_BASE) != 0) {
        return -1;
    }

    ce_header_t *h = (ce_header_t *)CE_LOAD_BASE;
    if (h->magic[0] != CE_MAGIC0 || h->magic[1] != CE_MAGIC1 ||
        h->magic[2] != CE_MAGIC2 || h->magic[3] != CE_MAGIC3) {
        return -1;
    }

    uint32_t img = h->image_size;
    uint32_t bss = h->bss_size;
    uint32_t api = h->api_offset;   /* read BEFORE sliding the image */
    if ((h->entry & 0x00FFFFFFu) != 0) return -1;   /* entry stays at 0; the
                                                     * high byte is the kind */
    if (img > CE_MAX_IMAGE) return -1;
    /* hardened bounds: the declared image must fit inside the file, the
     * bss is capped, and the API slot must lie within the image -- so a
     * corrupt or malicious .ce can never write outside its own area. */
    if (img + sizeof(ce_header_t) > size) return -1;
    if (bss > CE_MAX_BSS) return -1;
    if (api >= img || api + 4 > img) return -1;

    /* slide the raw image to the base (drop the 20-byte header) */
    memmove_((void *)CE_LOAD_BASE, (void *)(CE_LOAD_BASE + sizeof(ce_header_t)), img);

    /* zero the bss right after the image */
    memz((void *)(CE_LOAD_BASE + img), bss);

    /* install the API table pointer into the image's API slot */
    *(uint32_t *)(CE_LOAD_BASE + api) = (uint32_t)&ce_api;

    /* api_exit() lands back at after_ce with the kernel ESP restored */
    ce_ret_target = &&after_ce;
    ce_result = 0;
    ce_loaded_size = img + bss;

    /* run it on the given stack */
    ce_call(stack_sp, an, ce_argv);
after_ce:
    return (int)ce_result;
}
