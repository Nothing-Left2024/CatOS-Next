/* devfs.c - virtual devices under /dev.
 *
 * /dev itself is an ordinary FAT32 directory created at boot (so `ls /`
 * lists it and `cd /dev` works); everything below it is served here.
 * src/fs.c calls devfs_* before touching the FAT layer, which means the
 * shell (vfs.c -> fs_*), the CDE apps and every CE program (ce.c -> fs_*)
 * get identical semantics from their normal file calls.
 *
 * Node list (order = `ls /dev` order):
 *   null zero random full console tty0 version hostname uptime meminfo cpuinfo urandom
 *   hd0 hd0p1 hd0p2 hd1 ...      one entry per disk, then its partitions
 *
 * /dev/hdN is a *directory-like* node: `cd /dev/hd1` mounts that disk's
 * FAT32 volume and makes it the root (see fs_chdir -> fs_switch_disk).
 * Unlike a real devfs there is no open/close/read offset: each read starts
 * at the beginning and is bounded by the caller's buffer.
 */
#include "devfs.h"
#include "driver.h"
#include "vga.h"
#include "mm.h"
#include "proc.h"
#include "part.h"
#include "block.h"
#include "vol.h"
#include "smp.h"
#include "crypto.h"
#include <stdint.h>

typedef struct {
    const char *name;
    uint32_t    size;        /* 0 = derive from devfs_read() */
    int         readable;
    int         writable;
} dev_ent_t;

/* The array order is also the order shown by `ls /dev`. */
static const dev_ent_t devs[] = {
    { "null",      0, 1, 1 },   /* read: empty   write: discard */
    { "zero",     32, 1, 1 },   /* read: 32 NUL  write: discard */
    { "random",   16, 1, 1 },   /* read: PRNG    write: discard */
    { "full",      0, 1, 0 },   /* read: empty   write: ENOSPC */
    { "console",   0, 0, 1 },   /* write -> console + COM1 */
    { "tty0",      0, 0, 1 },   /* alias of console */
    { "version",   0, 1, 0 },
    { "hostname",  0, 1, 0 },
    { "uptime",    0, 1, 0 },
    { "meminfo",   0, 1, 0 },
    { "cpuinfo",   0, 1, 0 },
    { "urandom",  32, 1, 1 },   /* read: CSPRNG raw bytes */
};
#define NSTATIC ((int)(sizeof(devs) / sizeof(devs[0])))

/* node kinds below the character devices */
#define NK_DISK 1
#define NK_PART 2
#define NK_DYN  3        /* a driver-provided channel (Phase 9c) */

/* Convert v to decimal into out; returns digit count (no NUL appended). */
static int dec(uint32_t v, char *out) {
    char b[12]; int n = 0, k = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) out[k++] = b[--n];
    return k;
}
static int  scmp(const char *a, const char *b) {
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == b[i];
}
/* Bounded append used by device readers: every text node is rendered into a
 * caller-supplied buffer (devfs_size() passes only 160 bytes), so an
 * unbounded scpy() here used to walk off the end and smash the stack when
 * `ls /dev` sized /dev/cpuinfo on a machine with APs.  Returns the new
 * length, never exceeding cap-1. */
static int app(char *buf, int k, int cap, const char *s) {
    while (*s && k < cap - 1) buf[k++] = *s++;
    buf[k] = 0;
    return k;
}
static int app_dec(char *buf, int k, int cap, uint32_t v) {
    char tmp[12]; int n = dec(v, tmp);
    for (int i = 0; i < n && k < cap - 1; i++) buf[k++] = tmp[i];
    buf[k] = 0;
    return k;
}

/* ---- node numbering: static devices, then disk, disk's partitions ---- */
static int dyn_base(void);   /* defined below, used by node_at */

static int node_at(int want, int *kind, int *disk, int *part) {
    {
        int base = dyn_base();
        if (want >= base) {
            int i = want - base;
            if (i >= driver_dev_count()) return -1;
            if (kind) *kind = NK_DYN;
            if (disk) *disk = i;
            if (part) *part = -1;
            return 0;
        }
    }
    if (want < 0) return -1;
    if (want < NSTATIC) {
        if (kind) *kind = 0;
        if (disk) *disk = want;
        if (part) *part = -1;
        return 0;
    }
    int idx = NSTATIC;
    int nd = block_disk_count();
    for (int d = 0; d < nd; d++) {
        if (!part_scanned(d)) part_scan_disk(d);
        if (idx++ == want) {
            if (kind) *kind = NK_DISK;
            if (disk) *disk = d;
            if (part) *part = -1;
            return 0;
        }
        int np = part_count_disk(d);
        for (int p = 0; p < np; p++) {
            if (idx++ == want) {
                if (kind) *kind = NK_PART;
                if (disk) *disk = d;
                if (part) *part = p;
                return 0;
            }
        }
    }
    return -1;
}

/* First node index that belongs to a driver channel. */
static int dyn_base(void) {
    int n = NSTATIC;
    for (int d = 0; d < block_disk_count(); d++) {
        if (!part_scanned(d)) part_scan_disk(d);
        n += 1 + part_count_disk(d);
    }
    return n;
}

static int node_index_of(int kind, int disk, int part) {
    int idx = NSTATIC;
    for (int d = 0; d < block_disk_count(); d++) {
        if (d == disk && kind == NK_DISK) return idx;
        idx++;
        int np = part_count_disk(d);
        for (int p = 0; p < np; p++) {
            if (d == disk && kind == NK_PART && p == part) return idx;
            idx++;
        }
    }
    return -1;
}

int devfs_in(const char *abs) {
    if (!abs || abs[0] != '/' || abs[1] != 'd' ||
        abs[2] != 'e' || abs[3] != 'v') return 0;
    return abs[4] == 0 || abs[4] == '/';
}

int devfs_is_dir(const char *abs) {
    return devfs_in(abs) && abs[4] == 0;
}

int devfs_lookup(const char *abs) {
    if (!devfs_in(abs) || abs[4] != '/') return -1;   /* /dev itself */
    const char *leaf = abs + 5;
    if (!*leaf) return -1;
    for (const char *p = leaf; *p; p++)
        if (*p == '/') return -1;                     /* no subdirs */
    for (int i = 0; i < NSTATIC; i++)
        if (scmp(leaf, devs[i].name)) return i;

    /* driver-provided channel: /dev/<name> */
    for (int i = 0; i < driver_dev_count(); i++) {
        const char *dn = driver_dev_name(i);
        if (dn && scmp(leaf, dn)) return dyn_base() + i;
    }

    /* whole disk: hdN (or usb0/ahci1/...) */
    int d = block_find_disk(leaf);
    if (d >= 0) return node_index_of(NK_DISK, d, -1);

    /* partition: hd1p2 / usb0p1 / legacy hda2 */
    int pd = -1;
    uint32_t start = 0;
    if (part_locate(leaf, &pd, &start) == 0) {
        part_scan_disk(pd);
        int pi = part_index_of_lba(pd, start);
        if (pi >= 0) return node_index_of(NK_PART, pd, pi);
    }
    return -1;
}

int devfs_count(void) {
    int n = NSTATIC;
    for (int d = 0; d < block_disk_count(); d++) {
        if (!part_scanned(d)) part_scan_disk(d);
        n += 1 + part_count_disk(d);
    }
    return n + driver_dev_count();
}

const char *devfs_name(int i) {
    static char bufs[4][16];
    static int  which;
    int kind, disk, part;
    if (node_at(i, &kind, &disk, &part) != 0) return 0;
    char *out = bufs[which = (which + 1) & 3];
    if (kind == NK_DYN) return driver_dev_name(disk);
    if (kind == 0) return devs[disk].name;
    if (kind == NK_PART) return part_dev_name_disk(disk, part);
    block_disk_name(disk, out, 16);
    return out;
}

int devfs_node_is_dir(int i) {
    int kind, disk, part;
    if (node_at(i, &kind, &disk, &part) != 0) return 0;
    return kind == NK_DISK || kind == NK_PART;
}

/* Read the first FAT partition's boot sector (read-only, no mount) and say
 * whether it looks like FAT32/FAT16.  1 = FAT-like, 0 = not, -1 = no table. */
static int probe_volume(int disk) {
    uint32_t start = 0;
    for (int i = 0; i < part_count_disk(disk); i++) {
        part_ent_t *e = part_get_disk(disk, i);
        if (e && e->valid) { start = e->start_lba; break; }
    }
    uint8_t sec[512];
    if (block_read_disk(disk, start, 1, sec) != 0) return -1;
    if (sec[510] != 0x55 || sec[511] != 0xAA) return 0;
    if (sec[0x0B] != 0x00 || sec[0x0C] != 0x02) return 0;   /* 512 B/sector */
    if (sec[0x52] == 'F' && sec[0x53] == 'A' && sec[0x54] == 'T') return 2; /* FAT32 */
    if (sec[0x36] == 'F' && sec[0x37] == 'A' && sec[0x38] == 'T') return 1;
    return 1;                          /* mountable range, let fat_mount_at decide */
}

static int disk_summary(int disk, char *buf, int max) {
    int k = 0;
    buf[0] = 0;
    char nm[16];
    block_disk_name(disk, nm, sizeof(nm));
    k = app(buf, k, max, "block device /dev/");
    k = app(buf, k, max, nm);
    k = app(buf, k, max, "\n  kind=");
    k = app(buf, k, max, block_disk_kind(disk));
    k = app(buf, k, max, "  size=");
    k = app_dec(buf, k, max, block_disk_sectors(disk) / 2048u);
    k = app(buf, k, max, " MiB  sectors=");
    k = app_dec(buf, k, max, block_disk_sectors(disk));
    k = app(buf, k, max, "\n  table=");
    k = app(buf, k, max, part_count_disk(disk) == 0 ? "none" :
                          (part_is_gpt_disk(disk) ? "GPT" : "MBR"));
    k = app(buf, k, max, "  partitions=");
    k = app_dec(buf, k, max, (uint32_t)part_count_disk(disk));
    for (int i = 0; i < part_count_disk(disk) && k < max - 40; i++) {
        part_ent_t *e = part_get_disk(disk, i);
        if (!e || !e->valid) continue;
        k = app(buf, k, max, "\n    ");
        k = app(buf, k, max, part_dev_name_disk(disk, i));
        k = app(buf, k, max, "  type=0x");
        const char *hex = "0123456789abcdef";
        if (k < max - 1) buf[k++] = hex[(e->type >> 4) & 0xF];
        if (k < max - 1) buf[k++] = hex[e->type & 0xF];
        k = app(buf, k, max, "  ");
        k = app_dec(buf, k, max, e->sectors / 2048u);
        k = app(buf, k, max, " MiB");
    }
    int pv = probe_volume(disk);
    k = app(buf, k, max, "\n  volume=");
    k = app(buf, k, max, pv == 2 ? "FAT32" : pv == 1 ? "FAT" : "no filesystem");
    const char *tag = vol_tag_desc(disk);
    if (tag[0]) {
        k = app(buf, k, max, "  tag=");
        k = app(buf, k, max, tag);
    }
    k = app(buf, k, max, "\n  enter: cd /dev/");
    k = app(buf, k, max, nm);
    k = app(buf, k, max, "   erase: format ");
    k = app(buf, k, max, nm);
    k = app(buf, k, max, "\n");
    return k;
}

uint32_t devfs_size(int i) {
    char tmp[160];
    int kind, disk, part;
    if (node_at(i, &kind, &disk, &part) != 0) return 0;
    /* A driver channel is a one-shot ring: the generic path below measures
     * "size" by READING the node, which drains it before `cat` gets a turn.
     * Report 0 instead and let the reader pull whatever is there -- that is
     * what made the first `cat /dev/cmos` print nothing while a second one
     * worked (ls had already eaten the line). */
    if (kind == NK_DYN) return 0;
    if (kind == NK_DISK) return block_disk_sectors(disk) * 512u;
    if (kind == NK_PART) {
        part_ent_t *pe = part_get_disk(disk, part);
        return pe ? pe->sectors * 512u : 0;
    }
    const dev_ent_t *d = &devs[disk];
    if (d->size) return d->size;
    int n = devfs_read(i, tmp, (int)sizeof(tmp));
    return n > 0 ? (uint32_t)n : 0;
}

int devfs_read(int i, char *buf, int max) {
    int kind, disk, part;
    if (node_at(i, &kind, &disk, &part) != 0 || !buf || max < 2) return -1;
    if (kind == NK_DYN) return driver_dev_read(disk, buf, max);
    int k = 0;
    buf[0] = 0;

    if (kind == NK_DISK) return disk_summary(disk, buf, max);

    /* Partition node: report partition metadata (a text summary), not raw
     * sectors -- `cat /dev/hd0p1` should be readable, not a binary dump. */
    if (kind == NK_PART) {
        part_ent_t *pe = part_get_disk(disk, part);
        if (!pe || !pe->valid) return 0;
        const char *hex = "0123456789abcdef";
        k = app(buf, k, max, "block device ");
        k = app(buf, k, max, part_dev_name_disk(disk, part));
        k = app(buf, k, max, "\n  type=0x");
        if (k < max - 1) buf[k++] = hex[(pe->type >> 4) & 0xF];
        if (k < max - 1) buf[k++] = hex[pe->type & 0xF];
        k = app(buf, k, max, "  start LBA=");
        k = app_dec(buf, k, max, pe->start_lba);
        k = app(buf, k, max, "  sectors=");
        k = app_dec(buf, k, max, pe->sectors);
        k = app(buf, k, max, "  ");
        k = app_dec(buf, k, max, pe->sectors / 2);   /* KiB */
        k = app(buf, k, max, " KiB\n  disk=");
        k = app(buf, k, max, block_disk_kind(disk));
        const char *tag = vol_tag_desc(disk);
        if (tag[0]) { k = app(buf, k, max, "  tag="); k = app(buf, k, max, tag); }
        k = app(buf, k, max, "\n");
        return k;
    }

    const dev_ent_t *d = &devs[disk];
    if (!d->readable) return -1;
    switch (disk) {
    case 0:                                   /* /dev/null */
    case 3:                                   /* /dev/full reads are empty */
        return 0;
    case 1: {                                 /* /dev/zero */
        int n = max - 1 < 32 ? max - 1 : 32;
        for (int j = 0; j < n; j++) buf[j] = 0;
        return n;
    }
    case 2: {                                 /* /dev/random (CSPRNG raw bytes) */
        int n = max - 1 < 32 ? max - 1 : 32;
        crypto_rng_bytes((uint8_t *)buf, (uint32_t)n);
        return n;
    }
    case 11: {                                /* /dev/urandom (CSPRNG raw bytes) */
        int n = max - 1 < 32 ? max - 1 : 32;
        crypto_rng_bytes((uint8_t *)buf, (uint32_t)n);
        return n;
    }
    case 6:                                   /* /dev/version */
        k = app(buf, k, max, "CatOS 0.18 / CDE 0.18 / cmd\n");
        k = app(buf, k, max, "i386 32-bit  FAT32 + ISO9660 + AHCI/ATA/USB\n");
        break;
    case 7:                                   /* /dev/hostname */
        k = app(buf, k, max, "catos\n");
        break;
    case 8: {                                 /* /dev/uptime */
        uint32_t t = proc_ticks();
        k = app_dec(buf, k, max, t / 100);
        k = app(buf, k, max, " seconds (PIT ticks: ");
        k = app_dec(buf, k, max, t);
        k = app(buf, k, max, ")\n");
        break;
    }
    case 9: {                                 /* /dev/meminfo */
        uint32_t total = pfa_total_pages() * 4u;   /* KiB */
        uint32_t used  = pfa_used_pages() * 4u;
        k = app(buf, k, max, "MemTotal:  ");
        k = app_dec(buf, k, max, total);
        k = app(buf, k, max, " KiB\nMemUsed:   ");
        k = app_dec(buf, k, max, used);
        k = app(buf, k, max, " KiB\nMemFree:   ");
        k = app_dec(buf, k, max, total > used ? total - used : 0);
        k = app(buf, k, max, " KiB\nKHeap:     ");
        k = app_dec(buf, k, max, kheap_used());
        k = app(buf, k, max, " / ");
        k = app_dec(buf, k, max, kheap_arena());
        k = app(buf, k, max, " bytes\n");
        break;
    }
    case 10: {                                /* /dev/cpuinfo */
        k = app(buf, k, max, "vendor:   x86 (i386, 32-bit)\nCPUs:     ");
        k = app_dec(buf, k, max, (uint32_t)smp_cpu_count());
        k = app(buf, k, max, "\nAP online: ");
        k = app_dec(buf, k, max, (uint32_t)smp_online());
        k = app(buf, k, max, "\n");
        for (int c = 0; c < smp_online() && c < 8; c++) {
            k = app(buf, k, max, "ap");
            k = app_dec(buf, k, max, (uint32_t)c);
            k = app(buf, k, max, " ticks:  ");
            k = app_dec(buf, k, max, smp_ap_ticks(c));
            k = app(buf, k, max, "\n");
        }
        break;
    }
    default:
        return 0;                              /* console / tty0: not readable */
    }
    return k;
}

int devfs_write(int i, const char *data, uint32_t size) {
    int kind, disk, part;
    if (node_at(i, &kind, &disk, &part) != 0 || !data) return -1;
    if (kind == NK_DYN) return driver_dev_write(disk, data, (int)size);
    if (kind != 0) return -1;                  /* block nodes are read-only */
    const dev_ent_t *d = &devs[disk];
    if (!d->writable) return -1;               /* full + all read-only nodes */
    if (disk == 4 || disk == 5) {              /* console / tty0 */
        for (uint32_t k = 0; k < size; k++) {
            unsigned char c = (unsigned char)data[k];
            if (c == '\n' || (c >= 32 && c < 127)) vga_putc((char)c);
        }
        if (size && data[size - 1] != '\n') vga_putc('\n');
    }
    return 0;                                  /* null / zero / random: discard */
}
