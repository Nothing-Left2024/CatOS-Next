/* vfs.c - mount table + path routing (FAT32 root, ISO9660 on /cd). */

#include "vfs.h"
#include "iso.h"
#include "fs.h"
#include "vga.h"

static int cd_mounted;

int vfs_cd_mounted(void) { return cd_mounted; }

int vfs_mount_cd(void) {
    if (cd_mounted) return 0;
    if (iso_init() != 0) return -1;
    cd_mounted = 1;
    return 0;
}

int vfs_umount_cd(void) {
    if (!cd_mounted) return -1;
    cd_mounted = 0;
    return 0;
}

int vfs_is_cd(const char *path) {
    if (!cd_mounted || !path) return 0;
    const char *p = path;
    /* accept both "/cd" and "cd/..." for convenience */
    if (p[0] == '/') p++;
    if (p[0] != 'c' || p[1] != 'd') return 0;
    return (p[2] == 0 || p[2] == '/') ? 1 : 0;
}

/* "/cd" and "/cd/" -> "" ; "/cd/dir/f" -> "dir/f" */
static const char *cd_sub(const char *path) {
    const char *p = path;
    if (p[0] == '/') p++;
    p += 2;                       /* skip "cd" */
    while (*p == '/') p++;
    return p;
}

static void print_num(uint32_t v) {
    char b[12]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) vga_putc(b[--n]);
}

/* ---- ISO9660 listing: collect, sort, print in the same style as fs_list */
#define ISO_LIST_MAX 96
typedef struct {
    char     name[48];
    uint32_t size;
    int      is_dir;
} iso_ent_t;

typedef struct {
    iso_ent_t e[ISO_LIST_MAX];
    int       n;
} iso_list_state;

static int iso_name_cmp(const char *a, const char *b) {
    while (*a && *b) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static void iso_list_cb(int is_dir, const char *name, uint32_t size, void *ud) {
    iso_list_state *st = (iso_list_state *)ud;
    if (name[0] == '.' && (name[1] == 0 ||
        (name[1] == '.' && name[2] == 0))) return;      /* "." / ".." */
    if (st->n < ISO_LIST_MAX) {
        iso_ent_t *e = &st->e[st->n];
        int i = 0;
        while (name[i] && i < (int)sizeof(e->name) - 1) { e->name[i] = name[i]; i++; }
        e->name[i] = 0;
        e->size = size;
        e->is_dir = is_dir;
    }
    st->n++;
}

static void iso_sort(iso_list_state *st) {
    int n = st->n < ISO_LIST_MAX ? st->n : ISO_LIST_MAX;
    for (int i = 1; i < n; i++) {
        iso_ent_t key = st->e[i];
        int j = i - 1;
        while (j >= 0) {
            iso_ent_t *p = &st->e[j];
            int before = key.is_dir != p->is_dir ? key.is_dir
                       : iso_name_cmp(key.name, p->name) < 0;
            if (!before) break;
            st->e[j + 1] = *p;
            j--;
        }
        st->e[j + 1] = key;
    }
}

void vfs_list(const char *path) {
    if (cd_mounted && (path ? vfs_is_cd(path) : 0)) {
        static iso_list_state st;
        st.n = 0;
        const char *sub = cd_sub(path);
        if (iso_list(sub, iso_list_cb, &st) != 0) {
            vga_write("dir: cannot read ISO directory\n");
            return;
        }
        iso_sort(&st);
        int n = st.n < ISO_LIST_MAX ? st.n : ISO_LIST_MAX;

        vga_set_fg(VGA_LIGHT_CYAN);
        vga_write("Directory of ");
        vga_write(path);
        vga_set_fg(VGA_DARK_GREY);
        vga_write("  (");
        vga_set_fg(VGA_WHITE);
        print_num((uint32_t)st.n);
        vga_set_fg(VGA_DARK_GREY);
        vga_write(st.n == 1 ? " entry, ISO9660)" : " entries, ISO9660)");
        vga_write("\n");

        for (int i = 0; i < n; i++) {
            iso_ent_t *e = &st.e[i];
            int nl = 0; while (e->name[nl]) nl++;
            if (e->is_dir) {
                vga_set_fg(VGA_LIGHT_CYAN);
                vga_write("  d  ");
                vga_write(e->name);
                vga_putc('/');
                vga_set_fg(VGA_DARK_GREY);
                for (int k = nl + 1; k < 24; k++) vga_putc(' ');
                for (int k = 0; k < 10; k++) vga_putc(' ');
                vga_write("<DIR>\n");
            } else {
                vga_set_fg(VGA_WHITE);
                vga_write("  -  ");
                vga_write(e->name);
                vga_set_fg(VGA_DARK_GREY);
                for (int k = nl; k < 24; k++) vga_putc(' ');
                vga_set_fg(VGA_LIGHT_GREY);
                char b[12]; int bn = 0;
                uint32_t v = e->size;
                if (!v) b[bn++] = '0';
                while (v) { b[bn++] = (char)('0' + v % 10); v /= 10; }
                for (int k = bn; k < 11; k++) vga_putc(' ');
                while (bn) vga_putc(b[--bn]);
                vga_write(" B\n");
            }
            if (vga_page_aborted()) break;
        }
        if (n < st.n) {
            vga_set_fg(VGA_YELLOW);
            vga_write("  ... ");
            print_num((uint32_t)(st.n - n));
            vga_write(" more entries not shown\n");
        }
        vga_set_fg(VGA_WHITE);
        return;
    }
    fs_list(path);
}

int vfs_cat(const char *path) {
    if (cd_mounted && vfs_is_cd(path)) {
        static char buf[4096];
        int n = iso_read(cd_sub(path), buf, (int)sizeof(buf));
        if (n < 0) { vga_write("cat: not a file on the CD\n"); return -1; }
        for (int i = 0; i < n; i++) vga_putc(buf[i]);
        if (n == (int)sizeof(buf) - 1) vga_write("\n[truncated at 4096 bytes]\n");
        return 0;
    }
    return fs_cat(path);
}

int vfs_stat(const char *path, uint32_t *size, int *is_dir) {
    if (cd_mounted && vfs_is_cd(path)) {
        uint32_t lba = 0, sz = 0;
        int d = 0;
        if (iso_resolve(cd_sub(path), &lba, &sz, &d) != 0) return -1;
        if (size) *size = sz;
        if (is_dir) *is_dir = d;
        return 0;
    }
    return -1;
}

int vfs_exists(const char *path) {
    if (cd_mounted && vfs_is_cd(path))
        return vfs_stat(path, 0, 0) == 0;
    uint32_t clus = 0, size = 0;
    return fs_fs_ready() && fs_resolve_file(path, &clus, &size) == 0;
}
