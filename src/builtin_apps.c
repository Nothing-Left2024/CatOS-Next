#include "ce.h"
#include "vga.h"
#include "fs.h"
#include "fat.h"
#include "builtin_apps.inc"
#include "io.h"

/* Mirror the install summary on COM1 so a headless run can tell whether the
 * version file short-circuited the copy.  COM1 is already programmed by the
 * network init; the bounded wait keeps a machine without a serial port from
 * stalling here. */
static void com1(const char *s) {
    for (; s && *s; s++) {
        for (int i = 0; i < 10000; i++)
            if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*s);
    }
}

static void com1_int(int v) {
    char b[12];
    int n = 0;
    if (v == 0) { com1("0"); return; }
    if (v < 0) { com1("-"); v = -v; }
    while (v > 0 && n < 11) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0) { char t[2]; t[0] = b[--n]; t[1] = 0; com1(t); }
}

/*
 * Install the built-in CE apps and docs (embedded in the kernel image, i.e.
 * inside catos.iso) onto the FAT32 volume.
 *
 * The old implementation rewrote every file at every boot: 19 files, each a
 * full FAT32 cluster-chain write, which was a large part of the boot time.
 * Now the kernel keeps a *version file* at /bin/CEVER.TXT:
 *
 *     /bin/hello.ce 5123 8f2c1a04
 *     /bin/snake.ce 9012 13be77aa
 *     ...
 *
 * (path, byte size, FNV-1a 32-bit content hash).  On boot the file is read
 * once and compared with the manifest compiled into this kernel:
 *
 *   - identical manifest AND every file's FNV-1a matches the embedded
 *     blob: nothing is written (fast path: one small read + 22 reads).
 *   - otherwise only the files whose bytes really differ (or that are
 *     missing) are written, then the manifest is refreshed.
 *
 * So changing one CE app in the build rewrites exactly that one file on the
 * next boot, and an unchanged ISO rewrites nothing.
 *
 * The version file is only a hint, never the authority: it was written by
 * whichever kernel booted last.  When the ISO and the FAT32 volume come
 * from different builds, trusting it (or comparing sizes alone) would
 * leave an old .ce on disk -- which after v0.7 means a ring-3 program
 * containing port I/O and an immediate #GP(0).  Every install decision
 * is therefore made from a hash of the file's real contents.
 */

#define CEVER_PATH "/bin/CEVER.TXT"
#define CEVER_MAX  4096

static int s_len(const char *s) {
    int n = 0;
    if (!s) return 0;
    while (s[n]) n++;
    return n;
}

static int s_eq(const char *a, const char *b) {
    int i = 0;
    if (!a || !b) return 0;
    while (a[i] && a[i] == b[i]) i++;
    return a[i] == 0 && b[i] == 0;
}

/* case-insensitive compare, used for file names */
static int s_eq_ci(const char *a, const char *b) {
    int i = 0;
    if (!a || !b) return 0;
    for (;;) {
        unsigned char ca = (unsigned char)a[i], cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (unsigned char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (unsigned char)(cb + 32);
        if (ca != cb) return 0;
        if (!ca) return 1;
        i++;
    }
}

static void wr_int(int v) {    char b[12];
    int n = 0;
    if (v == 0) { vga_putc('0'); return; }
    if (v < 0) { vga_putc('-'); v = -v; }
    while (v > 0 && n < 11) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0) vga_putc(b[--n]);
}

/* ---- authoritative content check -------------------------------------
 * A version file is only a hint: it is written by whichever kernel booted
 * last.  If the ISO and the FAT32 volume come from different builds (or a
 * user copied a .ce by hand), the manifest can claim "up to date" while
 * /bin still holds an older program.  That is especially dangerous after
 * v0.7: an old snake.ce reads the PIT ports directly, so on a ring-3
 * kernel it dies with #GP(0).  Comparing the actual FNV-1a of every file
 * makes the install decision independent of the manifest's provenance.
 * Largest shipped blob is ~32 KiB, so a 64 KiB scratch buffer is plenty. */
#define VERIFY_MAX (64u * 1024u)
static uint8_t verify_buf[VERIFY_MAX];

static uint32_t fnv_bytes(const uint8_t *p, uint32_t n) {
    uint32_t h = 0x811C9DC5u;
    for (uint32_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x01000193u;
    }
    return h;
}

static int installed_bytes_match(const char *path, uint32_t size, uint32_t hash) {
    uint32_t clus = 0, sz = 0;
    if (fs_resolve_file(path, &clus, &sz) != 0 || sz != size) return 0;
    if (size == 0) return hash == fnv_bytes(verify_buf, 0);
    if (size > VERIFY_MAX) return 1;   /* cannot verify: trust the manifest */
    if (fat_read_file(clus, size, (char *)verify_buf) != 0) return 0;
    return fnv_bytes(verify_buf, size) == hash;
}

/* Does the entry carry the name the manifest asks for?  A file installed by
 * an older kernel only has a truncated 8.3 name (no LFN), so `ls` shows
 * "stacktes.ce" where the manifest says "stacktest.ce". */
static int installed_name_matches(const char *path) {
    const char *leaf = path;
    char shown[FS_NAME_MAX];
    for (const char *q = path; *q; q++) if (*q == '/') leaf = q + 1;
    if (fs_entry_name(path, shown, (int)sizeof(shown)) != 0) return 0;
    return s_eq_ci(shown, leaf);
}

/* ---- truncated directory names --------------------------------------
 * Directories created by an older kernel carry a truncated 8.3 name as
 * well: /appdevelop is stored as "appdevel" with no long-name entry, which
 * shows up in `ls /` as a misspelt directory.  There is no rename primitive
 * here, so rebuild it: create the correctly named directory, copy every
 * regular file across, then drop the old one (only if it ended up empty --
 * a nested directory makes fs_remove() refuse, and then nothing is lost).
 * Runs before the files are written so the docs land in the new directory.
 */
struct move_ctx {
    const char *old;
    const char *dst;
    int failed;
};

static void path_join(char *out, const char *dir, const char *name) {
    int i = 0;
    while (dir[i] && i < FS_PATH_MAX - 2) { out[i] = dir[i]; i++; }
    if (i > 0 && out[i - 1] != '/') out[i++] = '/';
    int j = 0;
    while (name[j] && i < FS_PATH_MAX - 1) out[i++] = name[j++];
    out[i] = 0;
}

static void move_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    struct move_ctx *c = (struct move_ctx *)ud;
    (void)size;
    if (is_dir) return;
    char src[FS_PATH_MAX], dst[FS_PATH_MAX];
    path_join(src, c->old, name);
    path_join(dst, c->dst, name);
    if (fs_copy(src, dst) != 0) { c->failed = 1; return; }
    /* copy + unlink = move; if the unlink fails the old directory simply
     * stays behind with a duplicate, which is harmless */
    fs_remove(src, 0);
}

/* returns 1 when the directory was rebuilt */
static int repair_dir(const char *path) {
    const char *leaf = path;
    for (const char *q = path; *q; q++) if (*q == '/') leaf = q + 1;

    char shown[FS_NAME_MAX];
    if (fs_entry_name(path, shown, (int)sizeof(shown)) != 0) {
        fs_mkdir(path);                    /* missing: create it */
        return 0;
    }
    if (s_eq_ci(shown, leaf)) return 0;     /* name is already right */

    /* Path of the entry as it is actually spelled on disk. */
    char parent[FS_PATH_MAX];
    int plen = (int)(leaf - path);
    parent[0] = 0;
    if (plen > 1) {
        int i;
        for (i = 0; i < plen - 1 && i < FS_PATH_MAX - 1; i++) parent[i] = path[i];
        parent[i] = 0;
    } else {
        parent[0] = '/';
        parent[1] = 0;
    }
    char oldfull[FS_PATH_MAX];
    path_join(oldfull, parent, shown);

    /* fs_mkdir(path) cannot be used while the truncated entry still
     * resolves through its 8.3 alias ("appdevel" matches "appdevelop"
     * truncated), so the contents are parked in a scratch directory:
     *   copy out -> remove the old entry -> create the right one -> move back
     */
    static const char *tmp = "/dirtmp";
    char dummy[FS_NAME_MAX];
    if (fs_entry_name(tmp, dummy, (int)sizeof(dummy)) == 0)
        fs_remove(tmp, 1);                 /* leftovers from an earlier run */

    int ok = (fs_mkdir(tmp) == 0);

    struct move_ctx c;
    if (ok) {
        c.old = oldfull;
        c.dst = tmp;
        c.failed = 0;
        fs_foreach(oldfull, move_cb, &c);
        ok = !c.failed;
    }
    if (ok) ok = (fs_remove(oldfull, 0) == 0);   /* refuses when not empty */
    if (ok) ok = (fs_mkdir(path) == 0);
    if (ok) {
        c.old = tmp;
        c.dst = path;
        c.failed = 0;
        fs_foreach(tmp, move_cb, &c);
        fs_remove(tmp, 0);
    }

    if (!ok) {
        vga_write("builtin: could not rebuild ");
        vga_write(path);
        vga_write(" (old directory left in place)\n");
        return 0;
    }
    return 1;
}

/* ---- progress hook (GUI installer) ----------------------------------
 * Writing a fresh /bin is the slow part of an install (~1 MiB of FAT
 * cluster chains).  The installer registers a callback and paints a real
 * progress bar instead of freezing on a static screen. */
static void (*ce_prog_cb)(int done, int total, const char *path);

void ce_install_progress(void (*cb)(int done, int total, const char *path)) {
    ce_prog_cb = cb;
}

void ce_install_builtins(void) {
    if (!fs_fs_ready()) return;

    int n = (int)(sizeof(builtin_files) / sizeof(builtin_files[0]));

    static char oldman[CEVER_MAX];
    int got = fs_read_text(CEVER_PATH, oldman, (int)sizeof(oldman) - 1);
    if (got < 0) got = 0;
    oldman[got] = 0;

    /* Directory names first: the docs below are installed by full path, so
     * "/appdevelop" has to exist under its real name before they are
     * written.  This is cheap (one lstat-like lookup) and idempotent. */
    int dirs_fixed = repair_dir("/appdevelop");

    /* ---- fast path: same version file AND every file's bytes and name match ---- */
    if (got > 0 && s_eq(oldman, builtin_manifest) && !dirs_fixed) {
        int ok = 1;
        for (int i = 0; i < n; i++) {
            if (!installed_bytes_match(builtin_files[i].path,
                                       builtin_files[i].len,
                                       builtin_files[i].hash)) { ok = 0; break; }
            if (!installed_name_matches(builtin_files[i].path)) { ok = 0; break; }
        }
        if (ok) {
            vga_write("builtin: ");
            wr_int(n);
            vga_write(" apps up-to-date (version file match)\n");
            com1("[ce] up-to-date, 0 writes\n");
            return;
        }
    }

    /* ---- selective install ---- */
    int written = 0, kept = 0, failed = 0, renamed = 0;
    for (int i = 0; i < n; i++) {
        const char *path = builtin_files[i].path;
        uint32_t size = builtin_files[i].len;
        if (ce_prog_cb) ce_prog_cb(i, n, path);

        /* Content is the truth: compare the actual bytes, never just the
         * size (two different .ce builds can have the same length). */
        int need = !installed_bytes_match(path, size, builtin_files[i].hash);

        /* Entries installed by an older kernel carry only a truncated 8.3
         * name -- no long-name entry -- so `ls` shows e.g. "stacktes.ce"
         * for "stacktest.ce".  Rewrite those entries so the name on disk
         * matches the name in the manifest (and in the docs). */
        if (!installed_name_matches(path)) {
            if (fs_remove(path, 0) == 0) { renamed++; need = 1; }
        }

        if (!need) { kept++; continue; }

        if (fs_write_raw(path, (const char *)builtin_files[i].data, size) == 0) {
            written++;
        } else {
            failed++;
            vga_write("builtin: install FAILED for ");
            vga_write(path);
            vga_write(" (disk full?)\n");
        }
    }

    /* Refresh the version file only when /bin is consistent with it.  A
     * failed write leaves the old file in place so the next boot retries. */
    if (failed == 0) {
        if (fs_write_raw(CEVER_PATH, builtin_manifest,
                         (uint32_t)s_len(builtin_manifest)) != 0)
            vga_write("builtin: could not write the version file\n");
    }

    renamed += dirs_fixed;         /* a rebuilt directory counts as renamed */
    vga_write("builtin: ");
    wr_int(written);
    vga_write(" written, ");
    wr_int(kept);
    vga_write(" unchanged");
    if (renamed) { vga_write(", "); wr_int(renamed); vga_write(" renamed"); }
    if (failed) { vga_write(", "); wr_int(failed); vga_write(" failed"); }
    vga_write("\n");

    com1("[ce] ");
    com1_int(written);
    com1(" written, ");
    com1_int(kept);
    com1(" unchanged");
    if (renamed) { com1(", "); com1_int(renamed); com1(" renamed"); }
    com1("\n");
}
