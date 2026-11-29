/* driver.c - Phase 9: builtin + user-installable driver table. */
#include "driver.h"
#include "io.h"
#include "klog.h"
#include "proc.h"

static drv_ent_t drvs[DRV_MAX];
static int       drv_n;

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
    if (drv_n >= DRV_MAX) { klog_add("DRV", "register: table full"); return -1; }
    if (find(name) >= 0) { klog_add("DRV", "register: name taken"); return -1; }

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
