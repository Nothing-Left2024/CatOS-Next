/* driver.c - Phase 9: builtin + user-installable driver table. */
#include "driver.h"
#include "io.h"
#include "klog.h"
#include "proc.h"
#include "fs.h"
#include "ce.h"

static drv_ent_t drvs[DRV_MAX];
static int       drv_n;

/* Most recent successful user registration.  drvinstall needs it because
 * the driver process is already gone when it looks, and a table scan
 * cannot distinguish "just adopted" from "was already there". */
static char last_reg[DRV_NAME_MAX];

static int slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static void copy_(char *d, const char *s, int cap) {
    int i = 0;
    if (s) while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static int same(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static int name_ok(const char *n) {
    if (!n || !*n || slen(n) >= DRV_NAME_MAX) return 0;
    for (int i = 0; n[i]; i++) {
        char c = n[i];
        int ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
        if (!ok) return 0;
    }
    return 1;
}

static int find(const char *name) {
    for (int i = 0; i < drv_n; i++)
        if (same(drvs[i].name, name)) return i;
    return -1;
}

const char *driver_kind_name(int kind) {
    switch (kind) {
    case DRV_KIND_BLOCK: return "block";
    case DRV_KIND_NET:   return "net";
    case DRV_KIND_INPUT: return "input";
    case DRV_KIND_CHAR:  return "char";
    case DRV_KIND_BUS:   return "bus";
    default:             return "?";
    }
}

int driver_register_builtin(const char *name, int kind, const char *info) {
    if (!name_ok(name) || drv_n >= DRV_MAX) return -1;
    if (find(name) >= 0) return -1;
    drv_ent_t *d = &drvs[drv_n++];
    copy_(d->name, name, DRV_NAME_MAX);
    d->kind = kind;
    d->builtin = 1;
    d->owner_pid = 0;
    d->io_base = 0;
    d->io_count = 0;
    copy_(d->info, info ? info : "", DRV_INFO_MAX);
    return 0;
}

int driver_register_user(const char *name, int kind, int io_base, int io_count) {
    if (!name_ok(name)) { klog_add("DRV", "register: bad name"); return -1; }
    if (drv_n >= DRV_MAX) { klog_add("DRV", "table full"); return -1; }

    /* A name held by a LIVE process cannot be taken, but an orphan entry
     * (its process exited) is a leftover, not a claim: let the new instance
     * adopt it.  Without this a driver could only ever be loaded once per
     * boot -- the second drvload/drvinstall always failed with "name taken"
     * because the first run left its entry behind. */
    {
        int ex = find(name);
        if (ex >= 0) {
            if (drvs[ex].builtin) { klog_add("DRV", "name is a builtin"); return -1; }
            if (drvs[ex].owner_pid > 0) { klog_add("DRV", "name taken"); return -1; }
            int pid0 = proc_current_pid();
            if (pid0 <= 0) { klog_add("DRV", "no owning process"); return -1; }
            drvs[ex].owner_pid = pid0;
            drvs[ex].kind = kind;
            drvs[ex].io_base = io_base;
            drvs[ex].io_count = io_count;
            copy_(drvs[ex].info, "user-installed driver", DRV_INFO_MAX);
            copy_(last_reg, name, DRV_NAME_MAX);
            klog_add("DRV", name);
            return 0;
        }
    }

    int pid = proc_current_pid();
    if (pid <= 0) { klog_add("DRV", "register: no owning process"); return -1; }

    /* One driver per process keeps the port grant unambiguous. */
    for (int i = 0; i < drv_n; i++)
        if (drvs[i].owner_pid == pid) {
            klog_add("DRV", "register: pid already owns a driver");
            return -1;
        }

    /* Ports are x86 IO space: 0..0xFFFF, and a small claim keeps a runaway
     * driver from grabbing the whole map. */
    if (io_count < 0 || io_count > DRV_IO_MAX) {
        klog_add("DRV", "register: bad port count");
        return -1;
    }
    if (io_base < 0 || io_base > 0xFFFF) {
        klog_add("DRV", "register: bad port base");
        return -1;
    }
    if (io_count > 0 && io_base + io_count - 1 > 0xFFFF) {
        klog_add("DRV", "register: port range overflows");
        return -1;
    }

    drv_ent_t *d = &drvs[drv_n++];
    copy_(d->name, name, DRV_NAME_MAX);
    d->kind = kind;
    d->builtin = 0;
    d->owner_pid = pid;
    copy_(last_reg, name, DRV_NAME_MAX);
    d->io_base = io_base;
    d->io_count = io_count;
    copy_(d->info, "user-installed driver", DRV_INFO_MAX);
    klog_add("DRV", name);
    return 0;
}

/* A user driver's process dying revokes its port grant, but the entry stays
 * in the table (owner_pid = -1) so `drivers` still shows what has been
 * installed.  That is what makes "install once, then inspect" meaningful
 * without a persistent driver database on disk. */
int driver_unregister_pid(int pid) {
    if (pid <= 0) return 0;
    int n = 0;
    for (int i = 0; i < drv_n; i++) {
        if (drvs[i].owner_pid == pid) {
            drvs[i].owner_pid = -1;
            drvs[i].io_count = 0;
            copy_(drvs[i].info, "installed (process exited)", DRV_INFO_MAX);
            n++;
        }
    }
    return n;
}

int driver_remove(const char *name) {
    int i = find(name);
    if (i < 0) return -1;
    if (drvs[i].builtin) return -1;              /* built-ins stay */
    for (int k = i; k < drv_n - 1; k++) drvs[k] = drvs[k + 1];
    drv_n--;
    return 0;
}

int driver_count(void) { return drv_n; }

const drv_ent_t *driver_at(int i) {
    if (i < 0 || i >= drv_n) return 0;
    return &drvs[i];
}

int driver_io_allowed(int pid, int port, int count) {
    if (pid <= 0 || count <= 0) return 0;
    for (int i = 0; i < drv_n; i++) {
        drv_ent_t *d = &drvs[i];
        if (d->owner_pid != pid || d->io_count <= 0) continue;
        if (port >= d->io_base && port + count - 1 < d->io_base + d->io_count)
            return 1;
    }
    return 0;
}

int driver_port_out(int pid, int port, int val, int width) {
    if (!driver_io_allowed(pid, port, width == 32 ? 4 : (width == 16 ? 2 : 1)))
        return -1;
    if (width == 32)      outl((uint16_t)port, (uint32_t)val);
    else if (width == 16) outw((uint16_t)port, (uint16_t)val);
    else                  outb((uint16_t)port, (uint8_t)val);
    return 0;
}

int driver_port_in(int pid, int port, int width, int *out) {
    if (!out) return -1;
    if (!driver_io_allowed(pid, port, width == 32 ? 4 : (width == 16 ? 2 : 1)))
        return -1;
    if (width == 32)      *out = (int)inl((uint16_t)port);
    else if (width == 16) *out = (int)inw((uint16_t)port);
    else                  *out = (int)inb((uint16_t)port);
    return 0;
}

int driver_info(const char *name, int *kind, int *owner,
                int *io_base, int *io_count) {
    int i = find(name);
    if (i < 0) return -1;
    if (kind)     *kind = drvs[i].kind;
    if (owner)    *owner = drvs[i].builtin ? 0 : drvs[i].owner_pid;
    if (io_base)  *io_base = drvs[i].io_base;
    if (io_count) *io_count = drvs[i].io_count;
    return 0;
}

int driver_unregister_owned(const char *name, int pid) {
    int i = find(name);
    if (i < 0) return -1;
    if (drvs[i].builtin) return -1;              /* built-ins stay */
    if (drvs[i].owner_pid != pid) return -1;     /* not yours */
    return driver_remove(name);
}

/* ---- persistence: /etc/drivers.conf ---------------------------------- */

#define CONF_MAX 12

static char conf_path[CONF_MAX][40];
static char conf_name[CONF_MAX][DRV_NAME_MAX];
static int  conf_n;
static int  conf_loaded;

/* ---- device data channels -------------------------------------------
 *
 * Registering a driver gives it IO ports, but a port-driven device also
 * needs a way to hand DATA to programs (a sensor reading, a frame, a
 * status line).  Each channel is a small kernel-side ring: the driver
 * pushes into it, /dev/<name> reads from it, and writes to /dev/<name> go
 * the other way.  The ring lives in the kernel, so neither side can
 * corrupt the other's buffer and no scheduler gymnastics are needed. */
#define DRV_DEV_MAX 4
#define DRV_DEV_BUF 1024

typedef struct {
    int      used;
    char     name[DRV_NAME_MAX];
    int      owner_pid;
    uint8_t  buf[DRV_DEV_BUF];
    int      head, tail, count;
} drv_dev_t;

static drv_dev_t drv_devs[DRV_DEV_MAX];

/* ---- interrupt ownership (Phase 9d) --------------------------------
 *
 * The kernel still owns the PIC and the IDT; a driver only asks to be told
 * when a line fires.  rq_count[irq] is bumped from the IRQ handler and read
 * (and cleared) by the owning driver, which keeps interrupt context free of
 * any user-space callback -- the safe half of an in-kernel/out-of-kernel
 * split. */
#define DRV_IRQ_MAX 16

static int      irq_owner[DRV_IRQ_MAX];
static uint32_t irq_count[DRV_IRQ_MAX];


int driver_conf_count(void) { return conf_n; }

int driver_conf_at(int i, const char **path, const char **name) {
    if (i < 0 || i >= conf_n) return -1;
    if (path) *path = conf_path[i];
    if (name) *name = conf_name[i];
    return 0;
}

static int conf_find_name(const char *name) {
    for (int i = 0; i < conf_n; i++) if (same(conf_name[i], name)) return i;
    return -1;
}
static int conf_find_path(const char *path) {
    for (int i = 0; i < conf_n; i++) if (same(conf_path[i], path)) return i;
    return -1;
}

static void conf_load(void) {
    if (conf_loaded) return;
    conf_loaded = 1;
    conf_n = 0;
    char buf[1024];
    int n = fs_read_text("/etc/drivers.conf", buf, (int)sizeof(buf) - 1);
    if (n <= 0) return;
    buf[n] = 0;
    int i = 0;
    while (i < n && conf_n < CONF_MAX) {
        char p[40], nm[DRV_NAME_MAX];
        int pn = 0, nn = 0, field = 0, any = 0;
        while (i < n && buf[i] != '\n') {
            char c = buf[i++];
            if (c == '\r') continue;
            if (c == '|') { field = 1; any = 1; continue; }
            if (!field) { if (pn < (int)sizeof(p) - 1) p[pn++] = c; }
            else        { if (nn < DRV_NAME_MAX - 1) nm[nn++] = c; }
        }
        i++;
        if (!any || !pn) continue;
        p[pn] = 0; nm[nn] = 0;
        copy_(conf_path[conf_n], p, 40);
        copy_(conf_name[conf_n], nm, DRV_NAME_MAX);
        conf_n++;
    }
}

static int conf_save(void) {
    char buf[1024];
    int o = 0;
    for (int i = 0; i < conf_n && o < (int)sizeof(buf) - 48; i++) {
        const char *p = conf_path[i];
        while (*p && o < (int)sizeof(buf) - 48) buf[o++] = *p++;
        buf[o++] = '|';
        p = conf_name[i];
        while (*p && o < (int)sizeof(buf) - 48) buf[o++] = *p++;
        buf[o++] = '\n';
    }
    return fs_write_raw("/etc/drivers.conf", buf, (uint32_t)o);
}

int driver_install(const char *path, const char *name) {
    conf_load();
    if (!path || !*path || !name_ok(name)) return -1;
    if (conf_find_name(name) >= 0) return -2;      /* already installed */
    if (conf_n >= CONF_MAX) return -3;
    copy_(conf_path[conf_n], path, 40);
    copy_(conf_name[conf_n], name, DRV_NAME_MAX);
    conf_n++;
    return conf_save();
}

int driver_uninstall(const char *name) {
    conf_load();
    int i = conf_find_name(name);
    if (i < 0) return -1;
    for (int k = i; k < conf_n - 1; k++) {
        copy_(conf_path[k], conf_path[k + 1], 40);
        copy_(conf_name[k], conf_name[k + 1], DRV_NAME_MAX);
    }
    conf_n--;
    driver_remove(name);
    return conf_save();
}

/* Run every installed driver.  Called after the volume is mounted; each one
 * goes through the normal .ce path, so a broken driver can only fail
 * itself. */
int driver_autoload(void) {
    conf_load();
    int ok = 0;
    for (int i = 0; i < conf_n; i++) {
        char *argv[2];
        argv[0] = conf_path[i];
        argv[1] = 0;
        /* Spawn each driver in its own ring-3 process.  A resident driver
         * (one that claims an IRQ/channel and loops forever) used to block
         * the boot inside ce_run_nested(); a background process lets the
         * shell come up while the driver keeps running. */
        int pid = proc_spawn(conf_path[i], 1, argv);
        if (pid > 0) ok++;
    }
    return ok;
}

const char *driver_last_registered(void) { return last_reg; }
void driver_clear_last_registered(void) { last_reg[0] = 0; }

/* ---- device channels ------------------------------------------------- */

int driver_dev_attach(const char *name) {
    if (!name_ok(name)) return -1;
    int pid = proc_current_pid();
    if (pid <= 0) return -1;
    for (int i = 0; i < DRV_DEV_MAX; i++)
        if (drv_devs[i].used && same(drv_devs[i].name, name)) {
            if (drv_devs[i].owner_pid == pid) return i;    /* idempotent */
            if (drv_devs[i].owner_pid > 0) return -1;      /* someone else's */
            /* The previous owner exited: keep the buffer (a program may
             * still be reading it) and hand the channel to the new run. */
            drv_devs[i].owner_pid = pid;
            return i;
        }
    for (int i = 0; i < DRV_DEV_MAX; i++) {
        if (drv_devs[i].used) continue;
        drv_devs[i].used = 1;
        copy_(drv_devs[i].name, name, DRV_NAME_MAX);
        drv_devs[i].owner_pid = pid;
        drv_devs[i].head = drv_devs[i].tail = drv_devs[i].count = 0;
        klog_add("DRV", "device channel up");
        return i;
    }
    return -1;
}

static int dev_find(const char *name, int pid) {
    for (int i = 0; i < DRV_DEV_MAX; i++)
        if (drv_devs[i].used && same(drv_devs[i].name, name)) {
            if (pid > 0 && drv_devs[i].owner_pid != pid) return -1;
            return i;
        }
    return -1;
}

static int dev_push_idx(int i, const void *data, int n) {
    drv_dev_t *d = &drv_devs[i];
    const uint8_t *p = (const uint8_t *)data;
    int put = 0;
    while (put < n && d->count < DRV_DEV_BUF) {
        d->buf[d->head] = p[put++];
        d->head = (d->head + 1) % DRV_DEV_BUF;
        d->count++;
    }
    return put;
}

static int dev_pull_idx(int i, void *out, int n) {
    drv_dev_t *d = &drv_devs[i];
    uint8_t *p = (uint8_t *)out;
    int got = 0;
    while (got < n && d->count > 0) {
        p[got++] = d->buf[d->tail];
        d->tail = (d->tail + 1) % DRV_DEV_BUF;
        d->count--;
    }
    return got;
}

int driver_dev_push(const char *name, const void *data, int n) {
    int i = dev_find(name, proc_current_pid());
    if (i < 0 || !data || n <= 0) return -1;
    return dev_push_idx(i, data, n);
}

int driver_dev_pull(const char *name, void *out, int n) {
    int i = dev_find(name, proc_current_pid());
    if (i < 0 || !out || n <= 0) return -1;
    return dev_pull_idx(i, out, n);
}

/* Called from devfs on behalf of whichever program opened /dev/<name>. */
int driver_dev_read(int i, char *buf, int max) {
    if (i < 0 || i >= DRV_DEV_MAX || !drv_devs[i].used) return -1;
    if (!buf || max < 1) return -1;
    return dev_pull_idx(i, buf, max);
}

int driver_dev_write(int i, const char *data, int n) {
    if (i < 0 || i >= DRV_DEV_MAX || !drv_devs[i].used) return -1;
    if (!data || n <= 0) return -1;
    return dev_push_idx(i, data, n);
}

/* Slots are handed out lowest-free and never freed (only their owner is
 * cleared), so "highest used slot + 1" is also the count of indices that
 * devfs can walk.  Returning the *number of active channels* instead made
 * /dev/<name> resolve to a different slot than the one holding the data as
 * soon as a gap existed -- which is exactly what happened when a channel was
 * published into slot 1 while slot 0 stayed empty. */
int driver_dev_count(void) {
    int hi = 0;
    for (int i = 0; i < DRV_DEV_MAX; i++) if (drv_devs[i].used) hi = i + 1;
    return hi;
}

const char *driver_dev_name(int i) {
    if (i < 0 || i >= DRV_DEV_MAX || !drv_devs[i].used) return 0;
    return drv_devs[i].name;
}

void driver_dev_release_pid(int pid) {
    for (int i = 0; i < DRV_DEV_MAX; i++)
        if (drv_devs[i].used && drv_devs[i].owner_pid == pid)
            drv_devs[i].owner_pid = -1;   /* keep the data readable */
}

int driver_irq_claim(int irq) {
    if (irq < 1 || irq >= DRV_IRQ_MAX) return -1;
    int pid = proc_current_pid();
    if (pid <= 0) return -1;
    int cur = irq_owner[irq];
    if (cur == pid) return 0;                  /* idempotent */
    if (cur > 0 && proc_alive(cur)) return -1;   /* someone else, alive */
    irq_owner[irq] = pid;
    irq_count[irq] = 0;
    klog_add("DRV", "irq claimed");
    return 0;
}

int driver_irq_poll(int irq) {
    if (irq < 1 || irq >= DRV_IRQ_MAX) return -1;
    int pid = proc_current_pid();
    if (pid <= 0 || irq_owner[irq] != pid) return -1;
    uint32_t n = irq_count[irq];
    irq_count[irq] = 0;
    return (int)n;
}

int driver_irq_release(int irq) {
    if (irq < 1 || irq >= DRV_IRQ_MAX) return -1;
    int pid = proc_current_pid();
    if (pid <= 0 || irq_owner[irq] != pid) return -1;
    irq_owner[irq] = 0;
    irq_count[irq] = 0;
    return 0;
}

/* Called from irq_dispatch() for every hardware IRQ.  Deliberately tiny:
 * one compare and one increment, no allocation, no locks. */
void driver_irq_notify(int irq) {
    if (irq < 1 || irq >= DRV_IRQ_MAX) return;
    if (irq_owner[irq] > 0) irq_count[irq]++;
}

/* Read-only view for diagnostics: who owns the line and how many events are
 * waiting.  Unlike driver_irq_poll() this does not clear the counter and does
 * not require ownership, so the shell can inspect a driver's state. */
void driver_irq_stat(int irq, int *owner, uint32_t *count) {
    if (owner) *owner = (irq >= 0 && irq < DRV_IRQ_MAX) ? irq_owner[irq] : 0;
    if (count) *count = (irq >= 0 && irq < DRV_IRQ_MAX) ? irq_count[irq] : 0;
}

void driver_irq_drop_pid(int pid) {
    for (int i = 1; i < DRV_IRQ_MAX; i++)
        if (irq_owner[i] == pid) { irq_owner[i] = 0; irq_count[i] = 0; }
}

void driver_init(void) {
    drv_n = 0;
    /* The drivers this kernel actually contains.  Kept in one place so
     * `drivers` is an honest picture of the build, and so a user driver
     * cannot silently take a name that is already in use. */
    driver_register_builtin("ata-pio",   DRV_KIND_BLOCK, "legacy IDE PIO block device");
    driver_register_builtin("ahci",      DRV_KIND_BLOCK, "SATA AHCI block device");
    driver_register_builtin("atapi",     DRV_KIND_BLOCK, "ATAPI CD-ROM");
    driver_register_builtin("pcnet",     DRV_KIND_NET,   "AMD PCnet (Am79c970)");
    driver_register_builtin("e1000",     DRV_KIND_NET,   "Intel 8254x");
    driver_register_builtin("vga-text",  DRV_KIND_CHAR,  "80x25 text console");
    driver_register_builtin("ps2-kbd",   DRV_KIND_INPUT, "PS/2 keyboard");
    driver_register_builtin("ps2-mouse", DRV_KIND_INPUT, "PS/2 mouse");
    driver_register_builtin("pci",       DRV_KIND_BUS,   "PCI configuration space");
    klog_add("DRV", "driver table ready");
}
