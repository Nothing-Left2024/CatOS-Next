/* iso.c - ISO9660 reader (read-only) for the boot CD.
 *
 * Directory records are the classic variable-length structures: length
 * byte, extent LBA (both-endian), data length, flags, name length, name,
 * plus padding to an even boundary.  A length of 0 means "rest of this
 * 2048-byte sector is padding", so the walk jumps to the next sector.
 */

#include "iso.h"
#include "atapi.h"

#define SEC 2048u
#define NAME_MAX 128

static int      iso_ok;
static uint32_t root_lba;
static uint32_t root_size;
static char     vol_id[33];

static uint32_t rd32le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int mem_eq(const void *a, const void *b, int n) {
    const uint8_t *x = a, *y = b;
    for (int i = 0; i < n; i++) if (x[i] != y[i]) return 0;
    return 1;
}

int iso_init(void) {
    uint8_t pvd[SEC];
    iso_ok = 0;
    if (!atapi_ready() && atapi_init() != 0) return -1;
    if (atapi_read(16, 1, pvd) != 0) return -1;
    if (!mem_eq(pvd + 1, "CD001", 5)) return -1;
    if (pvd[0] != 1) return -1;                    /* primary volume descriptor */

    for (int i = 0; i < 32; i++) vol_id[i] = (char)pvd[40 + i];
    vol_id[32] = 0;
    for (int i = 31; i >= 0; i--) if (vol_id[i] == ' ') vol_id[i] = 0; else break;

    const uint8_t *r = pvd + 156;                  /* root directory record */
    root_lba  = rd32le(r + 2);
    root_size = rd32le(r + 10);
    iso_ok = 1;
    return 0;
}

int iso_ready(void) { return iso_ok; }

void iso_info(char *out, int max) {
    int n = 0;
    const char *v = vol_id[0] ? vol_id : "ISO9660";
    while (*v && n < max - 1) out[n++] = *v++;
    out[n] = 0;
}

/* Copy and normalise a directory-record name: strip ";1", trailing dot,
 * and translate to lower case for a friendlier listing. */
static int rec_name(const uint8_t *rec, char *out, int max) {
    int nl = rec[32];
    int n = 0;
    for (int i = 0; i < nl && n < max - 1; i++) {
        char c = (char)rec[33 + i];
        if (c == ';') break;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        out[n++] = c;
    }
    while (n > 0 && out[n - 1] == '.') n--;
    out[n] = 0;
    return n;
}

typedef struct {
    iso_cb cb;
    void  *ud;
} list_ctx;

/* Walk one directory's records. */
static int walk(uint32_t lba, uint32_t size, list_ctx *ctx) {
    uint8_t sec[SEC];
    for (uint32_t off = 0; off < size; off += SEC) {
        if (atapi_read(lba + off / SEC, 1, sec) != 0) return -1;
        uint32_t i = 0;
        while (i + 34 <= SEC) {
            uint8_t len = sec[i];
            if (len == 0) break;                    /* padding to next sector */
            if (i + len > SEC || len < 34) break;
            const uint8_t *r = sec + i;
            uint8_t flags = r[25];
            char name[NAME_MAX];
            int nl = rec_name(r, name, sizeof(name));
            /* 0x00 = ".", 0x01 = ".." (name length 1, byte value) */
            int self = (r[32] == 1 && (r[33] == 0 || r[33] == 1));
            if (!self && nl > 0 && ctx && ctx->cb) {
                ctx->cb((flags & 0x02) ? 1 : 0, name, rd32le(r + 10), ctx->ud);
            }
            i += len;
        }
    }
    return 0;
}

/* We need the extent too, so lookup walks the directory itself instead of
 * reusing walk()'s callback interface. */
static int lookup_in(uint32_t dir_lba, uint32_t dir_size, const char *want,
                     uint32_t *out_lba, uint32_t *out_size, int *out_dir) {
    uint8_t sec[SEC];
    for (uint32_t off = 0; off < dir_size; off += SEC) {
        if (atapi_read(dir_lba + off / SEC, 1, sec) != 0) return -1;
        uint32_t i = 0;
        while (i + 34 <= SEC) {
            uint8_t len = sec[i];
            if (len == 0) break;
            if (i + len > SEC || len < 34) break;
            const uint8_t *r = sec + i;
            char name[NAME_MAX];
            int nl = rec_name(r, name, sizeof(name));
            int self = (r[32] == 1 && (r[33] == 0 || r[33] == 1));
            if (!self && nl > 0) {
                const char *a = want, *b = name;
                while (*a && *b) {
                    char ca = *a, cb = *b;
                    if (ca >= 'A' && ca <= 'Z') ca = (char)(ca - 'A' + 'a');
                    if (cb >= 'A' && cb <= 'Z') cb = (char)(cb - 'A' + 'a');
                    if (ca != cb) break;
                    a++; b++;
                }
                if (!*a && !*b) {
                    if (out_lba)  *out_lba  = rd32le(r + 2);
                    if (out_size) *out_size = rd32le(r + 10);
                    if (out_dir)  *out_dir  = (r[25] & 0x02) ? 1 : 0;
                    return 0;
                }
            }
            i += len;
        }
    }
    return -1;
}

int iso_list(const char *path, iso_cb cb, void *ud) {
    if (!iso_ok) return -1;
    uint32_t lba = root_lba, size = root_size;
    int is_dir = 1;
    const char *p = path;
    if (p && *p == '/') p++;
    while (p && *p) {
        while (*p == '/') p++;
        if (!*p) break;
        char comp[NAME_MAX];
        int n = 0;
        while (*p && *p != '/' && n < NAME_MAX - 1) comp[n++] = *p++;
        comp[n] = 0;
        if (lookup_in(lba, size, comp, &lba, &size, &is_dir) != 0) return -1;
        if (!is_dir) return -1;
    }
    list_ctx ctx = { cb, ud };
    return walk(lba, size, &ctx);
}

int iso_resolve(const char *path, uint32_t *lba, uint32_t *size, int *is_dir) {
    if (!iso_ok) return -1;
    uint32_t clba = root_lba, csize = root_size;
    int cdir = 1;
    const char *p = path;
    if (p && *p == '/') p++;
    if (!p || !*p) {
        if (lba) *lba = root_lba;
        if (size) *size = root_size;
        if (is_dir) *is_dir = 1;
        return 0;
    }
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        char comp[NAME_MAX];
        int n = 0;
        while (*p && *p != '/' && n < NAME_MAX - 1) comp[n++] = *p++;
        comp[n] = 0;
        if (!cdir) return -1;
        if (lookup_in(clba, csize, comp, &clba, &csize, &cdir) != 0) return -1;
    }
    if (lba) *lba = clba;
    if (size) *size = csize;
    if (is_dir) *is_dir = cdir;
    return 0;
}

int iso_read(const char *path, char *buf, int max) {
    uint32_t lba, size;
    int is_dir;
    if (iso_resolve(path, &lba, &size, &is_dir) != 0) return -1;
    if (is_dir || !buf || max <= 0) return -1;
    uint32_t total = size;
    int out = 0;
    uint8_t sec[SEC];
    for (uint32_t off = 0; off < total && out < max - 1; off += SEC) {
        if (atapi_read(lba + off / SEC, 1, sec) != 0) break;
        uint32_t n = total - off;
        if (n > SEC) n = SEC;
        for (uint32_t i = 0; i < n && out < max - 1; i++) buf[out++] = (char)sec[i];
    }
    buf[out] = 0;
    return out;
}
