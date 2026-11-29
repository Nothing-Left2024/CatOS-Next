/* perm.c - Phase 12: per-file owner/mode table kept in /etc/perms. */
#include "perm.h"
#include "fs.h"
#include "fat.h"
#include "auth.h"
#include "klog.h"

static perm_ent_t perms[PERM_MAX];
static int perm_n;

/* Set while perm_save() itself writes the table, so the write does not
 * recurse back into perm_can(). */
static int perm_internal;

static int same(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}
static void copy_(char *d, const char *s, int cap) {
    int i = 0;
    if (s) while (s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static int find(const char *path) {
    for (int i = 0; i < perm_n; i++)
        if (same(perms[i].path, path)) return i;
    return -1;
}

void perm_reset(void) { perm_n = 0; perm_internal = 0; }

int perm_can(const char *path, int write, int uid) {
    if (!path || !*path) return 1;
    if (perm_internal) return 1;
    if (uid == 0) return 1;                       /* root bypasses */
    int i = find(path);
    if (i < 0) return 1;                          /* unlisted = open */
    const perm_ent_t *e = &perms[i];
    if (e->uid >= 0 && e->uid == uid)
        return write ? (e->mode & 0200) != 0 : (e->mode & 0400) != 0;
    return write ? (e->mode & 0002) != 0 : (e->mode & 0004) != 0;
}

int perm_get(const char *path, int *mode, int *uid) {
    int i = find(path);
    if (i < 0) return -1;
    if (mode) *mode = perms[i].mode;
    if (uid) *uid = perms[i].uid;
    return 0;
}

int perm_set(const char *path, int mode, int uid) {
    if (!path || !*path) return -1;
    int i = find(path);
    if (i < 0) {
        if (perm_n >= PERM_MAX) return -1;
        i = perm_n++;
        copy_(perms[i].path, path, PERM_PATH_MAX);
        perms[i].mode = 0644;
        perms[i].uid = -1;
    }
    if (mode >= 0) perms[i].mode = mode & 0777;
    if (uid >= 0) perms[i].uid = uid;
    perm_save();
    return 0;
}

int perm_remove(const char *path) {
    int i = find(path);
    if (i < 0) return -1;
    for (int k = i; k < perm_n - 1; k++) perms[k] = perms[k + 1];
    perm_n--;
    perm_save();
    return 0;
}

int perm_count(void) { return perm_n; }

const perm_ent_t *perm_at(int i) {
    if (i < 0 || i >= perm_n) return 0;
    return &perms[i];
}

/* Parse "path|mode|uid" lines.  Mode is octal. */
int perm_load(void) {
    perm_n = 0;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file("/etc/perms", &clus, &size) != 0) return 0;
    if (size == 0) return 0;
    if (size > 2048) size = 2048;

    static char buf[2048];
    if (fat_read_file(clus, size, buf) != 0) return -1;

    int i = 0;
    while (i < (int)size && perm_n < PERM_MAX) {
        char path[PERM_PATH_MAX];
        int pn = 0, v = 0, uid = -1, field = 0, any = 0;

        while (i < (int)size && buf[i] != '\n') {
            char c = buf[i++];
            if (c == '\r') continue;
            if (c == '|') { field++; any = 1; continue; }
            if (field == 0) {
                if (pn < PERM_PATH_MAX - 1) path[pn++] = c;
            } else if (field == 1) {
                if (c >= '0' && c <= '7') v = v * 8 + (c - '0');
            } else if (field == 2) {
                if (c == '-') { uid = -1; }
                else if (c >= '0' && c <= '9') {
                    if (uid < 0) uid = 0;
                    uid = uid * 10 + (c - '0');
                }
            }
        }
        i++;                                  /* skip the newline */
        if (!any || pn == 0) continue;
        path[pn] = 0;
        copy_(perms[perm_n].path, path, PERM_PATH_MAX);
        perms[perm_n].mode = v & 0777;
        perms[perm_n].uid = uid;
        perm_n++;
    }
    klog_add("PERM", "/etc/perms loaded");
    return perm_n;
}

int perm_save(void) {
    static char buf[2048];
    int o = 0;

    for (int i = 0; i < perm_n && o < (int)sizeof(buf) - 32; i++) {
        const char *p = perms[i].path;
        while (*p && o < (int)sizeof(buf) - 32) buf[o++] = *p++;
        buf[o++] = '|';
        /* octal, 3 digits */
        buf[o++] = (char)('0' + ((perms[i].mode >> 6) & 7));
        buf[o++] = (char)('0' + ((perms[i].mode >> 3) & 7));
        buf[o++] = (char)('0' + (perms[i].mode & 7));
        buf[o++] = '|';
        if (perms[i].uid < 0) {
            buf[o++] = '-';
        } else {
            int u = perms[i].uid;
            char t[8];
            int n = 0;
            if (!u) t[n++] = '0';
            while (u) { t[n++] = (char)('0' + u % 10); u /= 10; }
            while (n) buf[o++] = t[--n];
        }
        buf[o++] = '\n';
    }

    perm_internal = 1;
    int rc = fs_write_raw("/etc/perms", buf, (uint32_t)o);
    perm_internal = 0;
    return rc;
}
