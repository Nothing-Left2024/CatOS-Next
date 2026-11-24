"""patch_kernel_fs.py - wire devfs into fs.c, create /dev + user home at boot."""
import os, sys
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)

def patch(path, subs):
    p = os.path.join(ROOT, path)
    s = open(p, encoding='utf-8').read()
    for a, b in subs:
        n = s.count(a)
        if n != 1:
            print('FAIL', path, 'count=%d' % n, repr(a[:78]))
            sys.exit(1)
        s = s.replace(a, b)
    open(p, 'w', encoding='utf-8', newline='\n').write(s)
    print('OK  ', path, len(subs), 'edits')

patch('src/fs.c', [
('#include "fs.h"\n#include "fat.h"',
 '#include "fs.h"\n#include "fat.h"\n#include "devfs.h"'),

# ---- fs_list: /dev is virtual, its children never exist on the FAT volume
("""    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    fat_dirent_t e;
    uint32_t clus = resolve_path(abs, &e);
    if (!clus) { vga_write("catos: dir: no such directory\\n"); return; }
    if (!(e.attr & FAT_ATTR_DIR)) { vga_write("catos: dir: not a directory\\n"); return; }

    static list_ctx_t c;
    c.n = 0;
    fat_iterate(clus, list_cb, &c);
    list_sort(&c);""",
"""    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    /* list_cb() inspects n83[0] to hide "." and "..", so virtual devices
     * need a harmless 8.3 placeholder whose first byte is not a dot. */
    static const uint8_t dn[11] =
        { 'D','E','V',' ',' ',' ',' ',' ',' ',' ',' ' };
    static list_ctx_t c;
    c.n = 0;
    if (devfs_is_dir(abs)) {
        for (int i = 0; i < devfs_count(); i++)
            list_cb(devfs_name(i), dn, FAT_ATTR_FILE, 0, devfs_size(i), &c);
    } else {
        if (devfs_in(abs)) { vga_write("catos: dir: no such directory\\n"); return; }
        fat_dirent_t e;
        uint32_t clus = resolve_path(abs, &e);
        if (!clus) { vga_write("catos: dir: no such directory\\n"); return; }
        if (!(e.attr & FAT_ATTR_DIR)) { vga_write("catos: dir: not a directory\\n"); return; }
        fat_iterate(clus, list_cb, &c);
    }
    list_sort(&c);"""),

# ---- fs_resolve_file (file_exists / fsize)
("""int fs_resolve_file(const char *path, uint32_t *cluster, uint32_t *size) {
    if (!fs_ready || !path || !*path) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    const char *leaf = abs;""",
"""int fs_resolve_file(const char *path, uint32_t *cluster, uint32_t *size) {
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

    const char *leaf = abs;"""),

# ---- fs_foreach (api->ls)
("""int fs_foreach(const char *path, fs_foreach_cb cb, void *ud) {
    if (!fs_ready || !cb) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path ? path : "/", abs);
    fat_dirent_t e;""",
"""int fs_foreach(const char *path, fs_foreach_cb cb, void *ud) {
    if (!fs_ready || !cb) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path ? path : "/", abs);
    if (devfs_is_dir(abs)) {
        struct foreach_ctx c;
        c.cb = cb; c.ud = ud;
        for (int i = 0; i < devfs_count(); i++)
            foreach_cb(devfs_name(i), 0, FAT_ATTR_FILE, 0, devfs_size(i), &c);
        return 0;
    }
    if (devfs_in(abs)) return -1;
    fat_dirent_t e;"""),

# ---- fs_read_text (api->cat)
("""int fs_read_text(const char *path, char *buf, int max) {
    if (!fs_ready || !buf || max < 1) return -1;
    uint32_t clus = 0, size = 0;""",
"""int fs_read_text(const char *path, char *buf, int max) {
    if (!fs_ready || !buf || max < 1) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    int dv = devfs_lookup(abs);
    if (dv >= 0) return devfs_read(dv, buf, max);
    if (devfs_in(abs)) return -1;
    uint32_t clus = 0, size = 0;"""),

# ---- fs_write_raw (api->save, fs_write_text)
("""int fs_write_raw(const char *path, const char *data, uint32_t size) {
    if (!fs_ready || !path || !*path || !data) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    /* split parent path + leaf name */""",
"""int fs_write_raw(const char *path, const char *data, uint32_t size) {
    if (!fs_ready || !path || !*path || !data) return -1;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    if (devfs_in(abs)) {
        int dv = devfs_lookup(abs);
        return dv >= 0 ? devfs_write(dv, data, size) : -1;
    }

    /* split parent path + leaf name */"""),

# ---- fs_cat (shell `cat`)
("""int fs_cat(const char *path) {
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) return FS_ERR_NOENT;""",
"""int fs_cat(const char *path) {
    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    int dv = devfs_lookup(abs);
    if (dv >= 0) {
        static char buf[256];
        int n = devfs_read(dv, buf, (int)sizeof(buf));
        if (n < 0) return FS_ERR_NOENT;
        for (int i = 0; i < n; i++) {
            unsigned char ch = (unsigned char)buf[i];
            if (ch == '\\n' || ch == '\\t' || ch == '\\r') vga_putc((char)ch);
            else if (ch >= 32 && ch < 127) vga_putc((char)ch);
            else if (ch) vga_putc('.');
        }
        vga_putc('\\n');
        return FS_OK;
    }
    if (devfs_in(abs)) return FS_ERR_NOENT;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) return FS_ERR_NOENT;"""),

# ---- refuse to create/remove/copy inside the virtual mount
("""static int create_path(const char *path, uint8_t type) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!path || !*path) return FS_ERR_INVAL;""",
"""static int create_path(const char *path, uint8_t type) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!path || !*path) return FS_ERR_INVAL;
    char chk[FS_PATH_MAX];
    abs_path(path, chk);
    if (devfs_in(chk)) return FS_ERR_INVAL;   /* /dev is virtual, read-only */"""),

("""    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    /* removing the cwd -- or a directory that contains it -- would leave""",
"""    char abs[FS_PATH_MAX];
    abs_path(path, abs);
    if (devfs_in(abs)) return FS_ERR_INVAL;
    /* removing the cwd -- or a directory that contains it -- would leave"""),

("""int fs_copy(const char *src, const char *dst) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!src || !*src || !dst || !*dst) return FS_ERR_INVAL;

    uint32_t sclus = 0, ssize = 0;""",
"""int fs_copy(const char *src, const char *dst) {
    if (!fs_ready) return FS_ERR_NOENT;
    if (!src || !*src || !dst || !*dst) return FS_ERR_INVAL;
    char chk_s[FS_PATH_MAX], chk_d[FS_PATH_MAX];
    abs_path(src, chk_s); abs_path(dst, chk_d);
    if (devfs_in(chk_s) || devfs_in(chk_d)) return FS_ERR_INVAL;

    uint32_t sclus = 0, ssize = 0;"""),

# ---- fs_entry_name: display name for a virtual device
("""    out[0] = 0;
    char abs[FS_PATH_MAX];
    abs_path(path, abs);

    const char *leaf = abs;""",
"""    out[0] = 0;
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

    const char *leaf = abs;"""),
])

# ---- build.sh: compile devfs.c
patch('build.sh', [
('src/kernel.c src/vga.c src/keyboard.c src/rtc.c src/shell.c src/fs.c',
 'src/kernel.c src/vga.c src/keyboard.c src/rtc.c src/shell.c src/fs.c src/devfs.c'),
])

# ---- boot: create /dev + /home/user and make the user directory the cwd
patch('src/shell.c', [
("""    else
        ce_install_builtins();      /* fallback: install built-in apps at boot */
    dbg("[sh] install\\n");""",
"""    else
        ce_install_builtins();      /* fallback: install built-in apps at boot */
    if (fs_fs_ready()) {
        /* /dev is a real FAT directory so `ls /` shows it and `cd /dev`
         * works; its children are virtual devices served by devfs.c.
         * /home/user is the login directory for the shell and the CDE. */
        fs_mkdir("/dev");
        fs_mkdir("/home");
        fs_mkdir("/home/user");
        fs_chdir("/home/user");    /* prompt() prints fs_pwd() */
    }
    dbg("[sh] install\\n");"""),
])

print('kernel fs / devfs patch complete')
