/* klog.c - Phase 5: ring-buffer kernel log persisted across boots. */
#include "klog.h"
#include "vga.h"
#include "fs.h"
#include "proc.h"

typedef struct {
    uint32_t tick;
    char     tag[KLOG_TAG_MAX];
    char     msg[KLOG_MSG_MAX];
} klog_ent_t;

static klog_ent_t ring[KLOG_MAX_LINES];
static int      head;              /* next write position */
static int      count;             /* valid entries */
static char     prev[KLOG_PREV_MAX];
static int      have_prev;

static void copy_(char *d, const char *s, int max) {
    int i = 0;
    if (s) while (s[i] && i < max - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}

static int append_(char *dst, int cap, int o, const char *s) {
    while (*s && o < cap - 1) dst[o++] = *s++;
    dst[o] = 0;
    return o;
}

static int append_dec_(char *dst, int cap, int o, uint32_t v) {
    char b[12]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n && o < cap - 1) dst[o++] = b[--n];
    dst[o] = 0;
    return o;
}

static void print_dec(uint32_t v) {
    char b[12]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) vga_putc(b[--n]);
}

void klog_init(void) {
    head = count = 0;
    have_prev = 0;
    prev[0] = 0;
    for (int i = 0; i < KLOG_MAX_LINES; i++) {
        ring[i].tick = 0;
        ring[i].tag[0] = 0;
        ring[i].msg[0] = 0;
    }
}

void klog_add(const char *tag, const char *msg) {
    klog_ent_t *e = &ring[head];
    e->tick = proc_ticks();        /* 0 before the PIT starts: harmless */
    copy_(e->tag, tag ? tag : "?", sizeof(e->tag));
    copy_(e->msg, msg ? msg : "", sizeof(e->msg));
    head = (head + 1) % KLOG_MAX_LINES;
    if (count < KLOG_MAX_LINES) count++;
}

int klog_count(void) { return count; }
int klog_has_prev(void) { return have_prev; }

static void print_line(const klog_ent_t *e) {
    vga_write("[");
    print_dec(e->tick);
    vga_write("] ");
    vga_write(e->tag);
    if (e->msg[0]) {
        vga_write(": ");
        vga_write(e->msg);
    }
    vga_write("\n");
}

int klog_dump(int include_prev) {
    if (include_prev) {
        if (!have_prev) {
            vga_write("dmesg: no previous boot log\n");
            return 0;
        }
        vga_write("--- previous boot (/var/log/klog) ---\n");
        vga_write(prev);
        if (prev[0] && prev[0] != '\n') vga_write("\n");
        return 1;
    }
    int start = (head - count + KLOG_MAX_LINES) % KLOG_MAX_LINES;
    for (int i = 0; i < count; i++) print_line(&ring[(start + i) % KLOG_MAX_LINES]);
    return count;
}

void klog_load_prev(void) {
    have_prev = 0;
    prev[0] = 0;
    if (!fs_fs_ready()) return;
    int n = fs_read_text("/var/log/klog", prev, (int)sizeof(prev) - 1);
    if (n > 0) {
        prev[n] = 0;
        have_prev = 1;
    }
}

int klog_save(void) {
    static char out[8192];
    if (!fs_fs_ready()) return -1;

    /* Older volumes predate /var; create it here so the log always has a
     * home even when the install panel never ran on this disk.  Existing
     * directories simply return FS_ERR_EXIST. */
    fs_mkdir("/var");
    fs_mkdir("/var/log");

    int o = 0;
    o = append_(out, sizeof(out), o, "=== boot ");
    o = append_dec_(out, sizeof(out), o, proc_ticks());
    o = append_(out, sizeof(out), o, " ===\n");

    int start = (head - count + KLOG_MAX_LINES) % KLOG_MAX_LINES;
    for (int i = 0; i < count && o < (int)sizeof(out) - 160; i++) {
        const klog_ent_t *e = &ring[(start + i) % KLOG_MAX_LINES];
        o = append_(out, sizeof(out), o, "[");
        o = append_dec_(out, sizeof(out), o, e->tick);
        o = append_(out, sizeof(out), o, "] ");
        o = append_(out, sizeof(out), o, e->tag);
        if (e->msg[0]) {
            o = append_(out, sizeof(out), o, ": ");
            o = append_(out, sizeof(out), o, e->msg);
        }
        o = append_(out, sizeof(out), o, "\n");
    }

    if (have_prev) {
        o = append_(out, sizeof(out), o, "=== previous boot ===\n");
        for (int i = 0; prev[i] && o < (int)sizeof(out) - 2; i++) out[o++] = prev[i];
        out[o] = 0;
    }

    return fs_write_raw("/var/log/klog", out, (uint32_t)o);
}
