#include "fs.h"
#include "perm.h"
#include "auth.h"
#include "fat.h"
#include "devfs.h"
#include "part.h"
#include "block.h"
#include "vga.h"
#include "shell.h"

/* CatOS filesystem: thin compatibility layer over the FAT32 driver.
 * All paths are handled as absolute; relative paths are joined to the
 * current working directory and normalised (".", ".."). */

static int      fs_ready = 0;
static uint32_t g_cwd;                  /* FAT cluster of current dir */
static char     cwd_path[FS_PATH_MAX];  /* absolute path, e.g. "/etc" */
static int      fs_vol_disk = -1;       /* disk the mounted volume lives on */
static char     fs_vol_name[16] = "";   /* "hd0p1" / "hd1" */

/* Phase 2: a small pool of independent in-memory file views.  The old code
 * had one global `g_ent` + `fs_buf`, so opening a second file silently
 * clobbered the first editor's unsaved buffer.  Each slot owns its buffer
 * and fs_entry_t; handles stay valid until fs_close_file(). */
typedef struct {
    fs_entry_t ent;
    char       data[FS_BUFFER_MAX + 1];
} fs_slot_t;
static fs_slot_t fs_slots[FS_MAX_OPEN];
static int       fs_slot_used[FS_MAX_OPEN];

/* ---------- tiny string helpers ---------- */
static int slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }
static int scmp(const char *a, const char *b) {
    while (*a && (*a == *b)) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}
static void scpy(char *d, const char *s) { while ((*d++ = *s++)); }
static void scat(char *d, const char *s) {
    while (*d) d++;
    scpy(d, s);
}
static void memz(void *d, int n) { unsigned char *p = (unsigned char *)d; while (n--) *p++ = 0; }
static void memcpy_(void *d, const void *s, int n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    while (n--) *dp++ = *sp++;
}

/* ---------- number printing (for fs_list) ---------- */
static void print_int(int v) {
    char b[12]; int i = 0;
    if (v == 0) { b[i++] = '0'; }
    if (v < 0) { v = -v; }
    while (v > 0) { b[i++] = '0' + (v % 10); v /= 10; }
    while (i > 0) { i--; vga_putc(b[i]); }
}

/* ---------- path helpers ---------- */
/* normalise "/a/./b/../c" -> "/a/c"; result always starts with '/' */
static void path_norm(const char *in, char *out) {
    char stack[FS_PATH_MAX / 2][FS_NAME_MAX];
    int sp = 0;
    const char *p = in;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        int l = (int)(p - s);
        if (l == 1 && s[0] == '.') continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') {
            if (sp > 0) sp--;
            continue;
        }
        if (l >= FS_NAME_MAX) l = FS_NAME_MAX - 1;
        if (sp < (int)(FS_PATH_MAX / 2)) {
            int i;
            for (i = 0; i < l; i++) stack[sp][i] = s[i];
            stack[sp][l] = 0;
            sp++;
        }
    }
    int o = 0;
    for (int i = 0; i < sp && o < FS_PATH_MAX - 2; i++) {
        out[o++] = '/';
        const char *n = stack[i];
        while (*n && o < FS_PATH_MAX - 1) out[o++] = *n++;
    }
    if (o == 0) out[o++] = '/';
    out[o] = 0;
}

/* return the absolute path for a (possibly relative) input path */
static void abs_path(const char *p, char *out) {
    char tmp[FS_PATH_MAX * 2];
    if (!p || !*p) {
        scpy(tmp, cwd_path);
    } else if (p[0] == '/') {
        scpy(tmp, p);
    } else {
        scpy(tmp, cwd_path);
        int l = slen(tmp);
        if (l > 0 && tmp[l - 1] != '/') scat(tmp, "/");
        scat(tmp, p);
    }
    path_norm(tmp, out);
}

/* resolve an absolute path (must start with '/'); returns FAT cluster of
 * the final component, or 0 on error. */
static uint32_t resolve_path(const char *abs, fat_dirent_t *out) {
    uint32_t cur = fat_root();
    int filled = 0;
    const char *p = abs;
    if (*p == '/') p++;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        int l = (int)(p - s);
        char name[FS_NAME_MAX];
        int i;
        if (l >= FS_NAME_MAX) l = FS_NAME_MAX - 1;
        for (i = 0; i < l; i++) name[i] = s[i];
        name[i] = 0;

        fat_dirent_t e;
        if (fat_lookup_name(cur, name, &e) != 0) return 0;
        cur = e.cluster;
        if (out) { *out = e; filled = 1; }
    }
    if (out && !filled) {           /* root path "/" has no components */
        out->attr = FAT_ATTR_DIR;
        out->cluster = fat_root();
        out->size = 0;
    }
    return cur;
}

/* ---------- lifecycle ---------- */
/* Copy the first *real* error into `keep` (never the "unknown error"
 * placeholder).  When several partitions fail in a row the first reason is
 * the interesting one: "NTFS volume ..." says far more than the generic
 * "no FAT32 partition in the table" the plain MBR probe ends with. */
static void keep_error(char *keep, int cap) {
    if (keep[0] || !fat_has_error()) return;
    const char *e = fat_last_error();
    int n = 0;
    while (e[n] && n < cap - 1) { keep[n] = e[n]; n++; }
    keep[n] = 0;
}

/* Mount whatever FAT32 volume the current disk holds.  Safe to call any time:
 * it re-reads the partition table first, so it also heals the case where a
 * volume was created (or a disk was swapped) after the boot-time probe.
 * Returns 1 when a volume is live, 0 otherwise with fat_last_error() set. */
int fs_ensure_mounted(void) {
    if (fs_ready) return 1;

    char keep[72];
    keep[0] = 0;
    fs_ready = 0;

    /* A volume switch may have left the block layer pointing at another
     * disk (block_read_disk() never moves it, but `disk N` does before it
     * unmounts).  Bind back to the disk the fs layer believes in. */
    if (fs_vol_disk >= 0 && fs_vol_disk < block_disk_count() &&
        block_cur_disk() != fs_vol_disk)
        block_select_disk(fs_vol_disk);

    part_init();                     /* pick up a table written since boot */
    int n = part_count();
    for (int i = 0; i < n; i++) {
        part_ent_t *pe = part_get(i);
        if (!pe || !pe->valid) continue;
        uint8_t t = pe->type;
        if (!(t == 0x0B || t == 0x0C || t == 0x01 || t == 0x06 || t == 0x07))
            continue;
        if (fat_mount_at(pe->start_lba) == 0) { fs_mount_done(); return 1; }
        keep_error(keep, sizeof(keep));
    }

    /* No usable entry in the table: let the plain MBR probe try (it also
     * covers a 0x0C entry the parser rejected). */
    if (fat_probe() == 0) { fs_mount_done(); return 1; }
    keep_error(keep, sizeof(keep));

    /* Last resort: 'format' always puts its volume at LBA 1.  This is what
     * rescues a disk whose new MBR has not been re-read yet. */
    if (fat_mount_at(1) == 0) { fs_mount_done(); return 1; }

    fs_ready = 0;
    if (keep[0]) fat_set_error(keep);
    return 0;
}

void fs_init(void) {
    fs_unmount();
    fat_clear_error();
    fs_ensure_mounted();
    g_cwd = fat_root();
    scpy(cwd_path, "/");
    for (int i = 0; i < FS_MAX_OPEN; i++) fs_slot_used[i] = 0;
}

const char *fs_last_error(void) { return fat_last_error(); }

int fs_fs_ready(void) { return fs_ready; }

void fs_mount_done(void) {
    fs_ready = 1;
    fs_vol_disk = block_cur_disk();
    fs_vol_name[0] = 0;
    if (fs_vol_disk >= 0) {
        int pi = part_index_of_lba(fs_vol_disk, fat_part_start());
        const char *nm = pi >= 0 ? part_dev_name_disk(fs_vol_disk, pi) : 0;
        int i = 0;
        if (nm) {
            while (nm[i] && i < (int)sizeof(fs_vol_name) - 1) { fs_vol_name[i] = nm[i]; i++; }
        } else {
            block_disk_name(fs_vol_disk, fs_vol_name, sizeof(fs_vol_name));
            i = slen(fs_vol_name);
            /* superfloppy (FAT at LBA 0): the disk name is the volume */
        }
        fs_vol_name[i] = 0;
    }
    g_cwd = fat_root();
    scpy(cwd_path, "/");
    for (int i = 0; i < FS_MAX_OPEN; i++) fs_slot_used[i] = 0;
}

void fs_unmount(void) {
    fs_ready = 0;
    fs_vol_disk = -1;
    fs_vol_name[0] = 0;
    g_cwd = fat_root();
    scpy(cwd_path, "/");
}

int fs_volume_disk(void) { return fs_vol_disk; }
const char *fs_volume_name(void) { return fs_vol_name[0] ? fs_vol_name : "-"; }

/* Create a FAT32 volume and mount it.  Returns 0 on success; on failure the
 * reason is in fat_last_error() (write refused, disk too small, ...). */
int fs_format(void) {
    fat_sync();                      /* flush the old volume's FAT first */
    fs_unmount();
    fat_clear_error();
    if (fat_mkfs() != 0) return -1;
    part_scan_disk(block_cur_disk());/* the table was just rewritten */
    if (!fs_ensure_mounted()) return -1;
    fs_chdir("/");
    return 0;
}

/* Format a *specific* disk: select it, rebuild the volume, stay there.
 * Used by `format DISK` and the installer.  Nothing is written to any
 * other drive. */
int fs_format_disk(int disk) {
    if (disk < 0 || disk >= block_disk_count()) return -1;
    if (fs_ready) fat_sync();
    fs_unmount();
    if (block_select_disk(disk) != 0) return -1;
    fat_clear_error();
    if (fat_mkfs() != 0) return -1;
    part_scan_disk(disk);
    if (!fs_ensure_mounted()) return -1;
    fs_chdir("/");
    return 0;
}

/* Switch the mounted volume to `disk` (first FAT partition / superfloppy).
 * The old volume is flushed first.  Returns 0 when live. */
int fs_switch_disk(int disk) {
    if (disk < 0 || disk >= block_disk_count()) return -1;
    if (fs_ready) fat_sync();
    fs_unmount();
    if (block_select_disk(disk) != 0) return -1;
    fat_clear_error();
    part_scan_disk(disk);
    if (!fs_ensure_mounted()) return -1;
    fs_chdir("/");
    return 0;
}

/* Switch to one particular partition of a disk (cd /dev/hd1p2). */
int fs_switch_volume(int disk, uint32_t start_lba) {
    if (disk < 0 || disk >= block_disk_count()) return -1;
    if (fs_ready) fat_sync();
    fs_unmount();
    if (block_select_disk(disk) != 0) return -1;
    fat_clear_error();
    part_scan_disk(disk);
    if (start_lba == 0) {
        if (!fs_ensure_mounted()) return -1;
    } else {
        if (fat_mount_at(start_lba) != 0) return -1;
        fs_mount_done();
    }
    fs_chdir("/");
    return 0;
}

uint32_t fs_cwd_index(void) { return g_cwd; }

/* ---------- chdir / mkdir / touch ---------- */
/* "cd /dev/hd1" enters that disk: the volume mounted from it becomes the
 * root the shell and all fs_* calls see.  /dev is virtual and exists on
 * every volume, so "cd /dev/hd0" always gets back to the system disk.
 * Returns 1 = switched, -1 = the device exists but has no FAT volume,
 * 0 = not a device path. */
static int chdir_device(const char *abs) {
    if (abs[0] != '/' || abs[1] != 'd' || abs[2] != 'e' || abs[3] != 'v' ||
        abs[4] != '/') return 0;
    const char *leaf = abs + 5;
    if (!*leaf) return 0;
    for (const char *q = leaf; *q; q++) if (*q == '/') return 0;

    int disk = block_find_disk(leaf);
    int part = -1;
    uint32_t start = 0;
    if (disk < 0) {
        if (part_locate(leaf, &part, &start) != 0) return 0;
        disk = part;
    }
    int rc = (part >= 0 && start) ? fs_switch_volume(disk, start)
                                  : fs_switch_disk(disk);
    return rc == 0 ? 1 : -1;
}

int fs_chdir(const char *path) {
    char abs[FS_PATH_MAX];
    if (!path || !*path) {              /* bare "cd" goes to the root */
        scpy(abs, "/");
    } else {
        abs_path(path, abs);
    }

    int dev = chdir_device(abs);
    if (dev > 0) return FS_OK;
    if (dev < 0) return FS_ERR_NODEV;

    if (!fs_ready) return FS_ERR_NOENT;

    /* /dev is virtual: it exists on every volume even when the volume has
     * no "dev" directory of its own, so "cd /dev" must never fail. */
    if (abs[0] == '/' && abs[1] == 'd' && abs[2] == 'e' && abs[3] == 'v' && !abs[4]) {
        g_cwd = fat_root();
        scpy(cwd_path, "/dev");
        return FS_OK;
    }

    fat_dirent_t e;
    uint32_t clus = resolve_path(abs, &e);
    if (!clus) return FS_ERR_NOENT;
    if (!(e.attr & FAT_ATTR_DIR)) return FS_ERR_NOTDIR;
    g_cwd = clus;
    scpy(cwd_path, abs);
    return FS_OK;
}

/* create a leaf (dir or file) at the end of `path` */
static int create_path(const char *path, uint8_t type) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!path || !*path) return FS_ERR_INVAL;
    char chk[FS_PATH_MAX];
    abs_path(path, chk);
    if (devfs_in(chk)) return FS_ERR_INVAL;   /* /dev is virtual, read-only */

    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    /* split parent path + leaf name */
    const char *leaf = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') leaf = q + 1;
    if (!*leaf) return FS_ERR_INVAL;

    char ppath[FS_PATH_MAX];
    int plen = (int)(leaf - abs);
    if (plen >= (int)sizeof(ppath)) return FS_ERR_INVAL;
    int i;
    for (i = 0; i < plen; i++) ppath[i] = abs[i];
    ppath[plen] = 0;

    fat_dirent_t pe;
    uint32_t pclus = resolve_path(ppath, &pe);
    if (!pclus) return FS_ERR_NOENT;
    if (!(pe.attr & FAT_ATTR_DIR)) return FS_ERR_NOTDIR;

    /* validate leaf name */
    if (!*leaf || !scmp(leaf, ".") || !scmp(leaf, "..")) return FS_ERR_INVAL;
    if (slen(leaf) >= FS_NAME_MAX) return FS_ERR_INVAL;
    for (const char *q = leaf; *q; q++)
        if (*q == '/' || *q < 32) return FS_ERR_INVAL;

    fat_dirent_t tmp;
    if (fat_lookup_name(pclus, leaf, &tmp) == 0) return FS_ERR_EXIST;

    uint8_t attr = (type == FS_DIR) ? FAT_ATTR_DIR : FAT_ATTR_FILE;
    int rc = fat_create(pclus, leaf, attr);
    return rc == 0 ? FS_OK : FS_ERR_FULL;
}

int fs_mkdir(const char *path) { return create_path(path, FS_DIR); }

int fs_touch(const char *path) {
    if (!fs_ready) return FS_ERR_NOENT;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    fat_dirent_t e;
    uint32_t clus = resolve_path(abs, &e);
    if (clus) {
        return (e.attr & FAT_ATTR_DIR) ? FS_ERR_NOTDIR : FS_OK;
    }
    return create_path(path, FS_FILE);
}

/* ---------- list / pwd ---------- */
#define LIST_MAX 128

typedef struct {
    char     name[FS_NAME_MAX];
    uint32_t size;
    uint8_t  is_dir;
} list_ent_t;

typedef struct {
    list_ent_t e[LIST_MAX];
    int        n;        /* entries seen (may exceed LIST_MAX) */
} list_ctx_t;

/* case-insensitive ASCII compare, used to sort the listing */
static int name_cmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int list_cb(const char *name, const uint8_t *n83, uint8_t attr,
                   uint32_t clus, uint32_t size, void *ud) {
    (void)clus;
    list_ctx_t *c = (list_ctx_t *)ud;
    if (n83[0] == '.') return 0;                /* hide "." and ".." */
    if (c->n < LIST_MAX) {
        list_ent_t *e = &c->e[c->n];
        int i = 0;
        while (name[i] && i < FS_NAME_MAX - 1) { e->name[i] = name[i]; i++; }
        e->name[i] = 0;
        e->size = size;
        e->is_dir = (attr & FAT_ATTR_DIR) ? 1 : 0;
    }
    c->n++;
    return 0;
}

/* insertion sort: directories first, then case-insensitive name */
static void list_sort(list_ctx_t *c) {
    int n = c->n < LIST_MAX ? c->n : LIST_MAX;
    for (int i = 1; i < n; i++) {
        list_ent_t key = c->e[i];
        int j = i - 1;
        while (j >= 0) {
            list_ent_t *p = &c->e[j];
            int before = key.is_dir != p->is_dir ? key.is_dir
                       : name_cmp(key.name, p->name) < 0;
            if (!before) break;
            c->e[j + 1] = *p;
            j--;
        }
        c->e[j + 1] = key;
    }
}

static void pad_to(const char *s, int width) {
    int n = slen(s);
    vga_write(s);
    for (int i = n; i < width; i++) vga_putc(' ');
}

void fs_list(const char *path) {
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    int dev = devfs_lookup(abs);

    /* A disk node (/dev/hd1) has no directory of its own: print what is on
     * the drive and how to enter/format it. */
    if (dev >= 0 && devfs_node_is_dir(dev)) {
        char buf[512];
        int n = devfs_read(dev, buf, (int)sizeof(buf) - 1);
        if (n > 0) { buf[n] = 0; vga_set_fg(VGA_LIGHT_GREY); vga_write(buf); }
        return;
    }
    if (!fs_ready && !devfs_is_dir(abs)) {
        vga_write("catos: no FAT32 volume. Run 'format' first.\n");
        return;
    }

    /* list_cb() inspects n83[0] to hide "." and "..", so virtual devices
     * need a harmless 8.3 placeholder whose first byte is not a dot. */
    static const uint8_t dn[11] =
        { 'D','E','V',' ',' ',' ',' ',' ',' ',' ',' ' };
    static list_ctx_t c;
    c.n = 0;
    if (devfs_is_dir(abs)) {
        for (int i = 0; i < devfs_count(); i++)
            list_cb(devfs_name(i), dn,
                    devfs_node_is_dir(i) ? FAT_ATTR_DIR : FAT_ATTR_FILE,
                    0, devfs_size(i), &c);
    } else {
        if (devfs_in(abs)) { vga_write("catos: dir: no such directory\n"); return; }
        fat_dirent_t e;
        uint32_t clus = resolve_path(abs, &e);
        if (!clus) { vga_write("catos: dir: no such directory\n"); return; }
        if (!(e.attr & FAT_ATTR_DIR)) { vga_write("catos: dir: not a directory\n"); return; }
        fat_iterate(clus, list_cb, &c);
    }
    list_sort(&c);

    int n = c.n < LIST_MAX ? c.n : LIST_MAX;

    /* header: path + entry count */
    vga_set_fg(VGA_LIGHT_CYAN);
    vga_write("Directory of ");
    vga_write(abs);
    vga_set_fg(VGA_DARK_GREY);
    vga_write("  (");
    vga_set_fg(VGA_WHITE);
    print_int(c.n);
    vga_set_fg(VGA_DARK_GREY);
    vga_write(c.n == 1 ? " entry)" : " entries)");
    vga_write("\n");

    for (int i = 0; i < n; i++) {
        list_ent_t *it = &c.e[i];
        if (it->is_dir) {
            vga_set_fg(VGA_LIGHT_CYAN);
            vga_write("  d  ");
            int nl = slen(it->name);
            vga_write(it->name);
            vga_putc('/');
            vga_set_fg(VGA_DARK_GREY);
            for (int k = nl + 1; k < 24; k++) vga_putc(' ');
            for (int k = 0; k < 10; k++) vga_putc(' ');
            vga_write("<DIR>\n");
        } else {
            vga_set_fg(VGA_WHITE);
            vga_write("  -  ");
            pad_to(it->name, 24);
            vga_set_fg(VGA_LIGHT_GREY);
            /* right-align the size in a 12-column field */
            char nb[16]; int nn = 0;
            uint32_t v = it->size;
            if (!v) nb[nn++] = '0';
            int grp = 0;
            while (v) {
                nb[nn++] = (char)('0' + v % 10);
                if (++grp == 3 && v >= 10) { nb[nn++] = ','; grp = 0; }
                v /= 10;
            }
            for (int k = nn; k < 11; k++) vga_putc(' ');
            while (nn) vga_putc(nb[--nn]);
            vga_write(" B\n");
        }
        if (vga_page_aborted()) break;      /* q at --More-- */
    }

    if (n < c.n) {
        vga_set_fg(VGA_YELLOW);
        vga_write("  ... ");
        print_int(c.n - n);
        vga_write(" more entries not shown\n");
    }
    vga_set_fg(VGA_WHITE);
}

void fs_pwd(char *out, int outlen) {
    if (!out || outlen < 1) return;
    int n = slen(cwd_path);
    if (n >= outlen) n = outlen - 1;
    int i;
    for (i = 0; i < n; i++) out[i] = cwd_path[i];
    out[n] = 0;
}

/* ---------- editor helpers ---------- */
fs_entry_t *fs_open_file(const char *path) {
    if (!fs_ready) return 0;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    /* split parent + leaf so we can remember the directory entry */
    const char *leaf = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') leaf = q + 1;

    char ppath[FS_PATH_MAX];
    int plen = (int)(leaf - abs);
    if (plen >= (int)sizeof(ppath)) return 0;
    int i;
    for (i = 0; i < plen; i++) ppath[i] = abs[i];
    ppath[plen] = 0;

    fat_dirent_t pe;
    uint32_t pclus = resolve_path(ppath, &pe);
    if (!pclus) return 0;

    fat_dirent_t e;
    /* resolve by display name so long file names (and their generated
     * NAME~1 short names) open exactly like 8.3 names do */
    if (fat_lookup_name(pclus, leaf, &e) != 0) return 0;
    if (e.attr & FAT_ATTR_DIR) return 0;

    /* The editor works on a RAM copy.  Opening a file larger than that
     * view would silently truncate it on the next save, so refuse instead
     * (the file itself stays intact on disk; cat/cp handle any size). */
    if (e.size > FS_BUFFER_MAX) return 0;

    /* Reserve a private slot BEFORE reading into it: a failed read must
     * release the slot, otherwise handles leak after a few bad opens. */
    int slot = -1;
    for (int k = 0; k < FS_MAX_OPEN; k++)
        if (!fs_slot_used[k]) { slot = k; break; }
    if (slot < 0) return 0;                   /* all handles in use */

    fs_slot_t *s = &fs_slots[slot];
    fs_entry_t *f = &s->ent;
    memz(f, sizeof(*f));
    f->data = s->data;
    f->type = FS_FILE;
    f->used = 1;
    f->cluster = e.cluster;
    f->parent_cluster = pclus;
    memcpy_(f->name83, e.name83, 11);
    i = 0;
    while (leaf[i] && i < FS_NAME_MAX - 1) { f->name[i] = leaf[i]; i++; }
    f->name[i] = 0;

    uint32_t sz = e.size;
    f->size = sz;
    if (fat_read_file(e.cluster, sz, f->data) != 0) return 0;
    f->data[sz] = 0;
    fs_slot_used[slot] = 1;
    return f;
}

void fs_close_file(fs_entry_t *f) {
    if (!f) return;
    for (int k = 0; k < FS_MAX_OPEN; k++)
        if (&fs_slots[k].ent == f) { fs_slot_used[k] = 0; return; }
}

int fs_open_count(void) {
    int n = 0;
    for (int k = 0; k < FS_MAX_OPEN; k++) if (fs_slot_used[k]) n++;
    return n;
}

fs_entry_t *fs_create_file(const char *path) {
    if (fs_touch(path) < 0) return 0;
    return fs_open_file(path);
}

int fs_file_size(const fs_entry_t *f) { return f ? (int)f->size : 0; }

int fs_append_line(fs_entry_t *f, const char *line) {
    if (!f || !line) return -1;
    int l = slen(line);
    if (f->size + (uint32_t)l + 1 > FS_BUFFER_MAX) return -1;
    uint32_t i;
    for (i = 0; i < (uint32_t)l; i++) f->data[f->size + i] = line[i];
    f->size += (uint32_t)l;
    f->data[f->size++] = '\n';
    f->data[f->size] = 0;
    return 0;
}

int fs_line_count(const fs_entry_t *f) {
    if (!f) return 0;
    int n = 0;
    for (int i = 0; i < f->size; i++)
        if (f->data[i] == '\n') n++;
    if (f->size && f->data[f->size - 1] != '\n') n++;
    return n;
}

int fs_get_line(const fs_entry_t *f, int idx, char *out, int outlen) {
    if (!f || !out || outlen < 1) return -1;
    int line = 0, o = 0;
    for (int i = 0; i < f->size; i++) {
        char c = f->data[i];
        if (c == '\n') {
            if (line == idx) { out[o] = 0; return 0; }
            line++;
        } else if (line == idx) {
            if (o < outlen - 1) out[o++] = c;
        }
    }
    if (line == idx) { out[o] = 0; return 0; }
    return -1;
}

int fs_delete_line(fs_entry_t *f, int idx) {
    if (!f) return -1;
    int line = 0, start = -1, end = -1;
    for (int i = 0; i <= f->size; i++) {
        if (i == f->size || f->data[i] == '\n') {
            if (line == idx) { start = (end < 0) ? 0 : end + 1; end = i; break; }
            end = i;
            line++;
        }
    }
    if (start < 0) return -1;
    int rest = (int)f->size - end - 1;
    if (rest < 0) rest = 0;
    for (int i = 0; i < rest; i++) f->data[start + i] = f->data[end + 1 + i];
    f->size = (uint32_t)(start + rest);
    f->data[f->size] = 0;
    return 0;
}

void fs_clear_file(fs_entry_t *f) {
    if (!f) return;
    f->size = 0;
    f->data[0] = 0;
}

int fs_save(fs_entry_t *f) {
    if (!fs_ready || !f) return -1;
    if (fat_write_file(f->cluster, f->data, f->size) != 0) return -1;
    for (int t = 0; t < 4; t++) {
        if (fat_update_entry(f->parent_cluster, f->name83, f->cluster, f->size) == 0) return 0;
    }
    return -1;
}

/* ---------- raw access (CE loader / CE system calls) ---------- */

int fs_resolve_file(const char *path, uint32_t *cluster, uint32_t *size) {
    if (!fs_ready || !path || !*path) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    int dv = devfs_lookup(abs);
    if (dv >= 0) {
        if (cluster) *cluster = 0;          /* never a real FAT cluster */
        if (size)    *size = devfs_size(dv);
        return 0;
    }
    if (devfs_in(abs)) return -1;

    const char *leaf = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') leaf = q + 1;
    if (!*leaf) return -1;

    char ppath[FS_PATH_MAX];
    int plen = (int)(leaf - abs);
    if (plen >= (int)sizeof(ppath)) return -1;
    int i;
    for (i = 0; i < plen; i++) ppath[i] = abs[i];
    ppath[plen] = 0;

    fat_dirent_t pe;
    uint32_t pclus = resolve_path(ppath, &pe);
    if (!pclus) return -1;

    fat_dirent_t e;
    /* long-name aware: a .ce called "crashtest.ce" is stored under a
     * generated 8.3 alias, which a raw fat_name83() lookup would miss */
    if (fat_lookup_name(pclus, leaf, &e) != 0) return -1;
    if (e.attr & FAT_ATTR_DIR) return -1;
    if (cluster) *cluster = e.cluster;
    if (size)    *size = e.size;
    return 0;
}

struct foreach_ctx { fs_foreach_cb cb; void *ud; };

static int foreach_cb(const char *name, const uint8_t *n83, uint8_t attr,
                      uint32_t clus, uint32_t size, void *ud) {
    (void)n83; (void)clus;
    struct foreach_ctx *c = (struct foreach_ctx *)ud;
    c->cb((attr & FAT_ATTR_DIR) ? 1 : 0, name, size, c->ud);
    return 0;
}

int fs_foreach(const char *path, fs_foreach_cb cb, void *ud) {
    if (!fs_ready || !cb) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path ? path : "/", abs);
    if (devfs_is_dir(abs)) {
        struct foreach_ctx c;
        c.cb = cb; c.ud = ud;
        for (int i = 0; i < devfs_count(); i++)
            foreach_cb(devfs_name(i), 0,
                       devfs_node_is_dir(i) ? FAT_ATTR_DIR : FAT_ATTR_FILE,
                       0, devfs_size(i), &c);
        return 0;
    }
    if (devfs_in(abs)) return -1;
    fat_dirent_t e;
    uint32_t clus = resolve_path(abs, &e);
    if (!clus) return -1;
    if (!(e.attr & FAT_ATTR_DIR)) return -1;

    struct foreach_ctx c;
    c.cb = cb;
    c.ud = ud;
    return fat_iterate(clus, foreach_cb, &c);
}

int fs_read_text(const char *path, char *buf, int max) {
    if (!fs_ready || !buf || max < 1) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    /* Phase 12: a file someone chmod-ed is checked; unlisted paths stay open. */
    if (!perm_can(abs, 0, auth_uid())) return -1;
    int dv = devfs_lookup(abs);
    if (dv >= 0) return devfs_read(dv, buf, max);
    if (devfs_in(abs)) return -1;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) return -1;
    uint32_t n = size;
    if (n >= (uint32_t)max) n = (uint32_t)max - 1;
    if (fat_read_file(clus, n, buf) != 0) return -1;
    return (int)n;
}

/* Write a text/binary file of any size.  This is the CE api->save() path
 * (compiler, assembler, linker, user apps).  It goes straight to the raw
 * multi-cluster writer: there is no 512-byte (or any other fixed) size cap
 * on files written to the FAT32 volume.  The single in-memory editor view
 * (g_ent) is not used here, so large writes never pass through its buffer. */
int fs_write_text(const char *path, const char *data, uint32_t size) {
    if (!fs_ready || !path || !*path || !data) return -1;
    return fs_write_raw(path, data, size);
}

/* Display name the entry at `path` really carries on disk.  A file created
 * by an old kernel can sit there under a truncated 8.3 name with no long
 * name entry ("STACKTES.CE" for "stacktest.ce"), which is what shows up in
 * `ls` and looks like a garbled file name.  The installer uses this to spot
 * the mismatch and rewrite the entry with a proper LFN. */
int fs_entry_name(const char *path, char *out, int max) {
    if (!fs_ready || !path || !*path || !out || max < 2) return -1;
    out[0] = 0;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    int dv = devfs_lookup(abs);
    if (dv >= 0) {
        const char *nm = devfs_name(dv);
        int i = 0;
        while (nm[i] && i < max - 1) { out[i] = nm[i]; i++; }
        out[i] = 0;
        return 0;
    }
    if (devfs_in(abs)) { scpy(out, "dev"); return 0; }

    const char *leaf = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') leaf = q + 1;
    if (!*leaf) return -1;

    char parent[FS_PATH_MAX];
    int plen = (int)(leaf - abs);
    if (plen <= 0) return -1;
    if (plen == 1) scpy(parent, "/");
    else {
        for (int i = 0; i < plen - 1; i++) parent[i] = abs[i];
        parent[plen - 1] = 0;
    }

    fat_dirent_t e;
    uint32_t pclus = resolve_path(parent, &e);
    if (!pclus) return -1;
    if (fat_lookup_name(pclus, leaf, &e) != 0) return -1;

    int i = 0;
    while (e.disp[i] && i < max - 1) { out[i] = e.disp[i]; i++; }
    out[i] = 0;
    return i ? 0 : -1;
}

/* raw write of arbitrary-size data (no FS_DATA_MAX limit).  If the file
 * already exists it is overwritten in place (chain extended/truncated by
 * fat_write_file); this lets a newer kernel refresh its built-in apps. */
int fs_write_raw(const char *path, const char *data, uint32_t size) {
    if (!fs_ready || !path || !*path || !data) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    if (!perm_can(abs, 1, auth_uid())) return -1;
    if (devfs_in(abs)) {
        int dv = devfs_lookup(abs);
        return dv >= 0 ? devfs_write(dv, data, size) : -1;
    }

    /* split parent path + leaf name */
    const char *leaf = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') leaf = q + 1;
    if (!*leaf) return -1;

    char parent[FS_PATH_MAX];
    int plen = (int)(leaf - abs);
    if (plen <= 0) return -1;
    if (plen == 1) scpy(parent, "/");
    else {
        for (int i = 0; i < plen - 1; i++) parent[i] = abs[i];
        parent[plen - 1] = 0;
    }

    fat_dirent_t e;
    uint32_t pclus = resolve_path(parent, &e);
    if (!pclus) return -1;
    if (!(e.attr & FAT_ATTR_DIR)) return -1;

    if (fat_lookup_name(pclus, leaf, &e) == 0) {
        if (e.attr & FAT_ATTR_DIR) return -1;      /* never write over a dir */
        /* existing file: overwrite in place, keep its first cluster */
        if (fat_write_file(e.cluster, data, size) != 0) {
            vga_write("WR overwrite FAIL "); vga_write(path); vga_write("\n"); return -1;
        }
        if (fat_update_entry(pclus, e.name83, e.cluster, size) != 0) {
            vga_write("WR upd FAIL "); vga_write(path); vga_write("\n"); return -1;
        }
        return 0;
    }

    if (fat_create(pclus, leaf, FAT_ATTR_FILE) != 0) {
        vga_write("WR create FAIL "); vga_write(path); vga_write("\n"); return -1;
    }
    if (fat_lookup_name(pclus, leaf, &e) != 0) {
        vga_write("WR lookup FAIL "); vga_write(path); vga_write("\n"); return -1;
    }
    if (fat_write_file(e.cluster, data, size) != 0) {
        vga_write("WR wf FAIL "); vga_write(path); vga_write("\n"); return -1;
    }
    if (fat_update_entry(pclus, e.name83, e.cluster, size) != 0) {
        vga_write("WR upd FAIL "); vga_write(path); vga_write("\n");
    }
    return 0;
}

/* ---------- remove / copy / cat / statfs ------------------------------ */

/* A directory being deleted recursively is first scanned into a small
 * name list, then every child is removed by path.  Copying the names out
 * matters: fat_iterate() keeps its cluster buffer in static storage, so a
 * recursive walk must not run inside the callback. */
#define RM_MAX_CHILD 32
#define RM_MAX_DEPTH 8
struct rm_ctx {
    int     n;
    uint8_t dir[RM_MAX_CHILD];
    char    name[RM_MAX_CHILD][56];
};

static int rm_collect_cb(const char *name, const uint8_t *n83, uint8_t attr,
                         uint32_t clus, uint32_t size, void *ud) {
    (void)clus; (void)size;
    struct rm_ctx *c = (struct rm_ctx *)ud;
    if (n83[0] == '.') return 0;                 /* "." / ".." */
    if (c->n >= RM_MAX_CHILD) return 1;
    int i = 0;
    while (name[i] && i < (int)sizeof(c->name[0]) - 1) { c->name[c->n][i] = name[i]; i++; }
    c->name[c->n][i] = 0;
    c->dir[c->n] = (attr & FAT_ATTR_DIR) ? 1 : 0;
    c->n++;
    return 0;
}

static int remove_rec(const char *abs, int recursive, int depth) {
    if (depth > RM_MAX_DEPTH) return FS_ERR_INVAL;
    if (!scmp(abs, "/")) return FS_ERR_INVAL;

    const char *leaf = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') leaf = q + 1;
    if (!*leaf) return FS_ERR_INVAL;

    char ppath[FS_PATH_MAX];
    int plen = (int)(leaf - abs);
    if (plen <= 0) return FS_ERR_INVAL;
    if (plen == 1) {
        scpy(ppath, "/");
    } else {
        for (int i = 0; i < plen - 1; i++) ppath[i] = abs[i];
        ppath[plen - 1] = 0;
    }

    fat_dirent_t pe, e;
    uint32_t pclus = resolve_path(ppath, &pe);
    if (!pclus) return FS_ERR_NOENT;
    if (fat_lookup_name(pclus, leaf, &e) != 0) return FS_ERR_NOENT;

    if (e.attr & FAT_ATTR_DIR) {
        if (e.cluster == g_cwd) return FS_ERR_INVAL;      /* busy: it is our cwd */
        if (!fat_dir_is_empty(e.cluster)) {
            if (!recursive) return FS_ERR_NOTEMPTY;
            struct rm_ctx c;
            c.n = 0;
            fat_iterate(e.cluster, rm_collect_cb, &c);
            for (int i = 0; i < c.n; i++) {
                char child[FS_PATH_MAX];
                scpy(child, abs);
                if (slen(child) + 1 + slen(c.name[i]) < FS_PATH_MAX) {
                    if (child[slen(child) - 1] != '/') scat(child, "/");
                    scat(child, c.name[i]);
                    remove_rec(child, 1, depth + 1);
                }
            }
        }
        if (fat_unlink(pclus, leaf) != 0) return FS_ERR_INVAL;
        fat_free_chain(e.cluster);           /* fat_unlink skips directories */
        fat_sync();
        return FS_OK;
    }

    if (fat_unlink(pclus, leaf) != 0) return FS_ERR_INVAL;
    return FS_OK;
}

/* 1 when `prefix` is `path` or one of its ancestors ("/a" vs "/a/b") */
static int path_is_prefix(const char *prefix, const char *path) {
    int n = slen(prefix);
    for (int i = 0; i < n; i++) if (prefix[i] != path[i]) return 0;
    return path[n] == 0 || path[n] == '/';
}

int fs_remove(const char *path, int recursive) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!path || !*path) return FS_ERR_INVAL;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    if (devfs_in(abs)) return FS_ERR_INVAL;
    /* removing the cwd -- or a directory that contains it -- would leave
     * the shell pointing at a freed cluster */
    if (path_is_prefix(abs, cwd_path)) return FS_ERR_INVAL;
    return remove_rec(abs, recursive, 0);
}

int fs_copy(const char *src, const char *dst) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!src || !*src || !dst || !*dst) return FS_ERR_INVAL;
    char chk_s[FS_PATH_MAX], chk_d[FS_PATH_MAX];
    abs_path(src, chk_s); abs_path(dst, chk_d);
    if (devfs_in(chk_s) || devfs_in(chk_d)) return FS_ERR_INVAL;

    uint32_t sclus = 0, ssize = 0;
    if (fs_resolve_file(src, &sclus, &ssize) != 0) return FS_ERR_NOENT;

    char dabs[FS_PATH_MAX], final[FS_PATH_MAX];
    abs_path(dst, dabs);
    fat_dirent_t de;
    uint32_t dclus = resolve_path(dabs, &de);
    if (dclus && (de.attr & FAT_ATTR_DIR)) {
        const char *base = src;
        for (const char *q = src; *q; q++) if (*q == '/') base = q + 1;
        scpy(final, dabs);
        if (slen(final) > 1) scat(final, "/");
        scat(final, base);
    } else {
        scpy(final, dabs);
    }

    const char *leaf = final;
    for (const char *q = final; *q; q++) if (*q == '/') leaf = q + 1;
    if (!*leaf) return FS_ERR_INVAL;
    char ppath[FS_PATH_MAX];
    int plen = (int)(leaf - final);
    if (plen <= 0) return FS_ERR_INVAL;
    if (plen == 1) {
        scpy(ppath, "/");
    } else {
        for (int i = 0; i < plen - 1; i++) ppath[i] = final[i];
        ppath[plen - 1] = 0;
    }

    fat_dirent_t pe, ee;
    uint32_t pclus = resolve_path(ppath, &pe);
    if (!pclus) return FS_ERR_NOENT;
    if (!(pe.attr & FAT_ATTR_DIR)) return FS_ERR_NOTDIR;

    /* overwrite: drop the old entry first so fat_copy() can create a new one */
    if (fat_lookup_name(pclus, leaf, &ee) == 0) {
        if (ee.attr & FAT_ATTR_DIR) return FS_ERR_NOTDIR;
        if (fat_unlink(pclus, leaf) != 0) return FS_ERR_INVAL;
    }
    return fat_copy(sclus, ssize, pclus, leaf) == 0 ? FS_OK : FS_ERR_FULL;
}

/* Split an absolute path into its parent directory + leaf name.
 * Returns 1 on success, 0 when the path has no leaf (i.e. "/"). */
static int split_leaf(const char *abs, char *parent, int psize,
                      const char **leaf) {
    const char *l = abs;
    for (const char *q = abs; *q; q++) if (*q == '/') l = q + 1;
    if (!*l) return 0;
    int n = (int)(l - abs);
    if (n <= 0) { if (psize > 1) { parent[0] = '/'; parent[1] = 0; } }
    else {
        if (n >= psize) n = psize - 1;
        for (int i = 0; i < n; i++) parent[i] = abs[i];
        parent[n] = 0;
        /* "/dir/" -> "/dir" (but keep a lone "/") */
        int pl = slen(parent);
        while (pl > 1 && parent[pl - 1] == '/') parent[--pl] = 0;
    }
    *leaf = l;
    return 1;
}

/* Rename a file or a directory.  FAT32 has no atomic rename, so the entry is
 * re-created under the new name, pointed at the same first cluster and size,
 * and only then is the old entry unlinked.  A directory keeps its own data
 * cluster (the freshly allocated one from fat_create() is released again),
 * which means the whole subtree moves with it. */
int fs_rename(const char *src, const char *dst) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!src || !*src || !dst || !*dst) return FS_ERR_INVAL;

    char sabs[FS_PATH_MAX], dabs[FS_PATH_MAX];
    abs_path(src, sabs);
    abs_path(dst, dabs);
    if (devfs_in(sabs) || devfs_in(dabs)) return FS_ERR_INVAL;
    if (scmp(sabs, dabs) == 0) return FS_OK;

    uint32_t sclus = 0, ssize = 0;
    fat_dirent_t se;
    uint32_t sroot = resolve_path(sabs, &se);
    if (!sroot) return FS_ERR_NOENT;
    if (sroot == fat_root()) return FS_ERR_INVAL;      /* the root itself */
    if (devfs_in(sabs)) return FS_ERR_INVAL;
    sclus = se.cluster;
    ssize = se.size;

    char sparent[FS_PATH_MAX], dparent[FS_PATH_MAX];
    const char *sleaf = 0, *dleaf = 0;
    if (!split_leaf(sabs, sparent, sizeof(sparent), &sleaf)) return FS_ERR_INVAL;
    if (!split_leaf(dabs, dparent, sizeof(dparent), &dleaf)) return FS_ERR_INVAL;
    if (!scmp(dleaf, ".") || !scmp(dleaf, "..")) return FS_ERR_INVAL;

    fat_dirent_t pe;
    uint32_t pclus_s = resolve_path(sparent, &pe);
    if (!pclus_s) return FS_ERR_NOENT;
    uint32_t pclus_d = resolve_path(dparent, &pe);
    if (!pclus_d) return FS_ERR_NOENT;

    fat_dirent_t tmp;
    if (fat_lookup_name(pclus_d, dleaf, &tmp) == 0) return FS_ERR_EXIST;

    /* the source is the shell's cwd: moving it would leave cwd dangling */
    if ((se.attr & FAT_ATTR_DIR) && path_is_prefix(sabs, cwd_path)) return FS_ERR_INVAL;

    if (fat_create(pclus_d, dleaf, se.attr) != 0) return FS_ERR_FULL;

    fat_dirent_t ne;
    if (fat_lookup_name(pclus_d, dleaf, &ne) != 0) {
        fat_unlink(pclus_d, dleaf);
        return FS_ERR_INVAL;
    }
    /* fat_create() allocated a fresh cluster for the new entry; the entry is
     * about to point at the source's chain instead, so release it. */
    uint32_t spare = ne.cluster;
    if (fat_update_entry(pclus_d, ne.name83, sclus,
                         (se.attr & FAT_ATTR_DIR) ? 0 : ssize) != 0) {
        fat_unlink(pclus_d, dleaf);
        return FS_ERR_INVAL;
    }
    if (spare >= 2 && spare != sclus) fat_free_chain(spare);

    /* The source entry must go away WITHOUT freeing its chain: that chain is
     * now owned by the destination entry.  Freeing it here (the obvious
     * fat_unlink()) leaves the renamed file pointing at free clusters, which
     * is how a later write ends up corrupting an unrelated file. */
    if (fat_unlink_keep(pclus_s, sleaf) != 0) {
        fat_sync();
        return FS_ERR_INVAL;
    }
    fat_sync();
    return FS_OK;
}

/* Read the CE header flag that build_ce.sh bakes in: the high byte of the
 * (always zero) entry field selects the program kind.  Older builds carry 0,
 * which is the historical "console" behaviour. */
int fs_ce_kind(const char *path) {
    if (!fs_ready) return -1;
    uint32_t clus = 0, size = 0;
    if (!path || !*path) return -1;
    if (fs_resolve_file(path, &clus, &size) != 0) return -1;
    if (size < 20) return -1;
    static uint8_t hdr[20];
    if (fat_read_file(clus, 20, (char *)hdr) != 0) return -1;
    if (hdr[0] != 'C' || hdr[1] != 'E' || hdr[2] != '0' || hdr[3] != '1')
        return -1;
    return (int)(hdr[7]);           /* entry >> 24 */
}

/* Build dir/name(.ce) and test whether it is a readable CE program. */
static int which_try(const char *dir, const char *name, char *out, int cap) {
    char cand[FS_PATH_MAX + 32];
    int n = 0;
    if (dir && *dir) {
        const char *d = dir;
        while (*d && n < (int)sizeof(cand) - 1) cand[n++] = *d++;
        if (n > 0 && cand[n - 1] != '/' && n < (int)sizeof(cand) - 1)
            cand[n++] = '/';
    }
    const char *s = name;
    while (*s && n < (int)sizeof(cand) - 6) cand[n++] = *s++;
    int had_ce = n >= 3 && cand[n - 3] == '.' &&
                 ((cand[n - 2] | 0x20) == 'c') && ((cand[n - 1] | 0x20) == 'e');
    if (!had_ce) { cand[n++] = '.'; cand[n++] = 'c'; cand[n++] = 'e'; }
    cand[n] = 0;
    if (fs_ce_kind(cand) < 0) return -1;
    if (out && cap > 0) {
        int i = 0;
        while (cand[i] && i < cap - 1) { out[i] = cand[i]; i++; }
        out[i] = 0;
    }
    return 0;
}

int fs_which(const char *name, char *out, int cap) {
    if (!fs_ready || !name || !*name) return -1;
    if (!out || cap <= 0) return -1;
    out[0] = 0;

    /* An explicit path (absolute or with a slash) is used as written; a
     * missing .ce is appended. */
    for (const char *q = name; *q; q++)
        if (*q == '/') return which_try(0, name, out, cap);

    /* 1) current directory FIRST (requirement: prefer the cwd's .ce) */
    char pwd[FS_PATH_MAX];
    fs_pwd(pwd, (int)sizeof(pwd));
    if (which_try(pwd, name, out, cap) == 0) return 0;

    /* 2) every directory in $PATH, in order */
    const char *pathvar = shell_env_get("PATH");
    if (!pathvar || !*pathvar) pathvar = "/bin:/usr/bin:/usr/local/bin";
    const char *d = pathvar;
    while (*d) {
        const char *e = d;
        while (*e && *e != ':') e++;
        int dl = (int)(e - d);
        if (dl > 0) {
            char dir[96];
            if (dl > (int)sizeof(dir) - 1) dl = (int)sizeof(dir) - 1;
            for (int i = 0; i < dl; i++) dir[i] = d[i];
            dir[dl] = 0;
            if (which_try(dir, name, out, cap) == 0) return 0;
        }
        d = (*e == ':') ? e + 1 : e;
    }
    /* 3) last-resort /bin (covers a broken/custom PATH) */
    return which_try("/bin", name, out, cap);
}

int fs_cat(const char *path) {
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    int dv = devfs_lookup(abs);
    if (dv >= 0) {
        static char buf[256];
        int n = devfs_read(dv, buf, (int)sizeof(buf));
        if (n < 0) return FS_ERR_NOENT;
        for (int i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)buf[i];
            if (ch == '\n' || ch == '\t' || ch == '\r') vga_putc((char)ch);
            else if (ch >= 32 && ch < 127) vga_putc((char)ch);
            else if (ch) vga_putc('.');
        }
        vga_putc('\n');
        return FS_OK;
    }
    if (devfs_in(abs)) return FS_ERR_NOENT;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) return FS_ERR_NOENT;
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    uint32_t csz = fat_cluster_size();
    uint32_t c = clus, done = 0;
    while (done < size && c >= 2) {
        if (fat_read_cluster(c, buf) != 0) break;
        uint32_t take = (size - done) < csz ? (size - done) : csz;
        for (uint32_t i = 0; i < take; i++) {
            unsigned char ch = buf[i];
            if (ch == '\n' || ch == '\t' || ch == '\r') vga_putc((char)ch);
            else if (ch >= 32 && ch < 127) vga_putc((char)ch);
            else vga_putc('.');
        }
        done += take;
        if (done >= size) break;
        uint32_t n = fat_get(c);
        if (n == FAT_EOC) break;
        c = n;
    }
    vga_putc('\n');
    return FS_OK;
}

void fs_statfs(uint32_t *total_kb, uint32_t *free_kb, uint32_t *cluster_bytes) {
    uint32_t csz = fat_cluster_size();
    if (cluster_bytes) *cluster_bytes = csz;
    if (total_kb)   *total_kb = (uint32_t)(((uint64_t)fat_total_clusters() * csz) / 1024);
    if (free_kb)    *free_kb  = (uint32_t)(((uint64_t)fat_free_clusters() * csz) / 1024);
}
