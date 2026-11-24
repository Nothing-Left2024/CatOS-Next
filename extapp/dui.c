/*
 * dui.c - small shared toolkit for the desktop shell.
 *
 * The CE runtime is freestanding: no libc, no malloc helpers, no snprintf.
 * Everything here is the minimum the shell needs, written so it can be
 * reused by every module instead of being copied into each of them:
 *
 *   - bounded string helpers (never read or write past a limit)
 *   - path normalisation / join / up, so "..", "." and doubled slashes
 *     never leak into a status bar or into the next join
 *   - two ls() callbacks and a stable sort (dirs first, then by name)
 *   - one thin wrapper over the kernel's popup-menu API
 */
#include "desktop.h"

char ui_tmp_a[4096];
char ui_tmp_b[PATH_MAX];

/* ------------------------------------------------------------------ */
/* strings                                                             */
/* ------------------------------------------------------------------ */

int slen(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

void scpy(char *d, const char *s) {
    if (!d) return;
    while (s && *s) *d++ = *s++;
    *d = 0;
}

void scpy_n(char *d, const char *s, int max) {
    int i = 0;
    if (!d || max <= 0) return;
    for (; i < max - 1 && s && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

void scat(char *d, const char *s) {
    if (!d) return;
    while (*d) d++;
    while (s && *s) *d++ = *s++;
    *d = 0;
}

int scmp(const char *a, const char *b) {
    if (!a) a = "";
    if (!b) b = "";
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

int sstr(const char *hay, const char *needle) {
    if (!hay || !needle) return 0;
    for (int i = 0; hay[i]; i++) {
        int j = 0;
        while (needle[j] && hay[i + j] == needle[j]) j++;
        if (!needle[j]) return 1;
    }
    return 0;
}

int is_space(char c) { return c == ' ' || c == '\t'; }

void app_uint(char *d, unsigned v) {
    char b[12];
    int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (*d) d++;
    while (n) *d++ = b[--n];
    *d = 0;
}

int split_words(char *s, char **out, int max) {
    int n = 0;
    while (*s) {
        while (*s && is_space(*s)) s++;
        if (!*s) break;
        if (n < max) out[n++] = s;
        while (*s && !is_space(*s)) s++;
        if (*s) *s++ = 0;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* paths                                                               */
/* ------------------------------------------------------------------ */

/* In-place normalisation: collapse '//', resolve '.' and '..', keep a
 * leading '/'.  The kernel normalises too, but the shell keeps its own
 * string for the status bar and for the next path_join(); leaving
 * "/bin/.." in it was what made deep paths grow without ever going up. */
void path_clean(char *p) {
    char out[PATH_MAX + 32];
    int o = 0;
    const char *q = p;
    out[o++] = '/';
    out[o] = 0;
    while (*q) {
        while (*q == '/') q++;
        if (!*q) break;
        const char *s = q;
        while (*q && *q != '/') q++;
        int l = (int)(q - s);
        if (l == 1 && s[0] == '.') continue;
        if (l == 2 && s[0] == '.' && s[1] == '.') {
            if (o > 1) {
                o--;
                while (o > 1 && out[o - 1] != '/') o--;
                if (o > 1) o--;
            }
            out[o] = 0;
            continue;
        }
        if (o > 1) out[o++] = '/';
        for (int i = 0; i < l && o < PATH_MAX + 30; i++) out[o++] = s[i];
        out[o] = 0;
    }
    scpy(p, out);
}

void path_join(char *out, const char *base, const char *name) {
    char t[PATH_MAX + 32];
    if (!base || !base[0]) scpy(t, "/");
    else scpy_n(t, base, sizeof(t));
    if (slen(t) > 1) scat(t, "/");
    scat(t, name ? name : "");
    path_clean(t);
    scpy_n(out, t, PATH_MAX);
}

void path_up(char *p) {
    char t[PATH_MAX + 32];
    scpy_n(t, p, sizeof(t));
    if (slen(t) > 1) scat(t, "/..");
    path_clean(t);
    scpy_n(p, t, PATH_MAX);
}

/* "/home/user/a.txt" -> "/home/user"; "/a" -> "/" */
void path_dir(char *out, const char *file) {
    char t[PATH_MAX + 32];
    scpy_n(t, file && file[0] ? file : "/", sizeof(t));
    path_clean(t);
    int cut = -1;
    for (int i = 0; t[i]; i++) if (t[i] == '/') cut = i;
    if (cut > 0) t[cut] = 0;
    else scpy(t, "/");
    scpy_n(out, t, PATH_MAX);
}

/* ------------------------------------------------------------------ */
/* directory listing                                                   */
/* ------------------------------------------------------------------ */

/* "." is dropped, ".." kept: the list doubles as a "go up" affordance. */
void ui_ls_cb(int is_dir, const char *name, unsigned int size, void *ud) {
    struct ls_buf *b = (struct ls_buf *)ud;
    (void)size;
    if (!b || b->n >= FS_MAX || !name) return;
    if (scmp(name, ".") == 0) return;
    scpy_n(b->name[b->n], name, FS_NAME);
    /* ".." is always a directory, whatever the FAT entry says, so it sorts
     * to the top of the list like every other folder */
    b->dir[b->n] = (is_dir || scmp(name, "..") == 0) ? 1 : 0;
    b->n++;
}

/* directories only (plus ".."): used by the Save As destination picker */
void ui_lsdirs_cb(int is_dir, const char *name, unsigned int size, void *ud) {
    struct ls_buf *b = (struct ls_buf *)ud;
    (void)size;
    if (!b || b->n >= FS_MAX || !name) return;
    if (scmp(name, ".") == 0) return;
    if (!is_dir && scmp(name, "..") != 0) return;
    scpy_n(b->name[b->n], name, FS_NAME);
    scat(b->name[b->n], "/");
    b->dir[b->n] = 1;
    b->n++;
}

/* insertion sort: directories first, then case-insensitive by name */
void ls_sort(struct ls_buf *b) {
    for (int i = 1; i < b->n; i++) {
        char name[FS_NAME];
        int dir = b->dir[i];
        scpy(name, b->name[i]);
        int j = i - 1;
        while (j >= 0) {
            int before;
            /* directories first: a file that precedes a directory has to
             * move right (the comparison used to be inverted, which put
             * every folder at the bottom of the list) */
            if (b->dir[j] != dir) before = b->dir[j] < dir;
            else {
                const char *a = b->name[j], *c = name;
                int d = 0;
                while (*a && *c) {
                    int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a;
                    int cb = (*c >= 'A' && *c <= 'Z') ? *c + 32 : *c;
                    if (ca != cb) { d = ca - cb; break; }
                    a++; c++;
                }
                if (!d) d = (unsigned char)*a - (unsigned char)*c;
                before = d > 0;
            }
            if (!before) break;
            scpy(b->name[j + 1], b->name[j]);
            b->dir[j + 1] = b->dir[j];
            j--;
        }
        scpy(b->name[j + 1], name);
        b->dir[j + 1] = dir;
    }
}

/* "name.ce" (case-insensitive, at least one character in front) */
int is_ce(const char *name) {
    int n = slen(name);
    if (n < 4) return 0;
    if (name[n - 3] != '.') return 0;
    char a = name[n - 2], b = name[n - 1];
    return (a == 'c' || a == 'C') && (b == 'e' || b == 'E');
}

/* 1 = GUI program, 0 = console program, -1 = unreadable / not a .ce */
int file_kind(const char *path) {
    if (!path || !path[0]) return -1;
    return CE_API()->fs_ce_kind(path);
}

/* ------------------------------------------------------------------ */
/* context menus                                                       */
/* ------------------------------------------------------------------ */

int menu_open(int x, int y) {
    return CE_API()->cde_popup_start(x, y);
}

void menu_item(const char *label, int tag) {
    CE_API()->cde_popup_item(label, tag, 0);
}

void menu_sep(void) {
    CE_API()->cde_popup_item("", 0, CDE_MENU_SEP);
}

void menu_show(void) {
    CE_API()->cde_popup_show();
}

void menu_close(void) {
    CE_API()->cde_popup_close();
}
