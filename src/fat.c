#include "fat.h"
#include "journal.h"
#include "block.h"
#include "io.h"

/* ---------- fixed layout constants ---------- */
/* Partition starts at LBA 2048 (1 MiB), leaving LBA 1..2047 free for a
 * GRUB core.img so the disk can boot CatOS directly (see install.c).  The
 * old value of 1 left no room between the MBR and the filesystem. */
#define PART_START    2048u
/* Tail of the disk kept outside the FAT32 volume for the boot chain.  The
 * installer writes the kernel image there (see boot_install() in install.c),
 * so the volume must not claim those sectors or a later allocation would
 * overwrite the kernel.  24 MiB leaves room for a ~10 MiB image plus growth. */
#define KERNEL_RESERVE_SECS 49152u
#define RESERVED      32u
#define NUM_FATS      2u
#define ROOT_CLUS     2u
#define DENT_SIZE     32

/* ---------- tiny freestanding helpers ---------- */
static void memz(void *d, int n) {
    unsigned char *p = (unsigned char *)d;
    while (n--) *p++ = 0;
}
static void memcpy_(void *d, const void *s, int n) {
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;
    while (n--) *dp++ = *sp++;
}
static int slen_(const char *s) { int n = 0; while (s[n]) n++; return n; }
static char upper_(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
static char lower_(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

/* ---------- on-disk directory entry ---------- */
struct __attribute__((packed)) dent {
    uint8_t  name[11];
    uint8_t  attr;
    uint8_t  ntres;
    uint8_t  crt_tenth;
    uint16_t crt_time;
    uint16_t crt_date;
    uint16_t acc_date;
    uint16_t clus_hi;
    uint16_t wrt_time;
    uint16_t wrt_date;
    uint16_t clus_lo;
    uint32_t size;
};

/* ---------- volume state (geometry is dynamic) ---------- */
static uint8_t  fat_cache[FAT_CACHE_MAX];   /* whole FAT #1 cached */
static uint32_t part_start   = PART_START;
static uint32_t fat_sz       = 0;           /* sectors per FAT */
static uint32_t data_start   = 0;           /* LBA of cluster 2 */
static uint32_t root_clus    = ROOT_CLUS;
static uint32_t next_free    = 3;           /* allocation hint */
static uint32_t vol_clusters = 0;           /* usable clusters */
static uint32_t max_clus     = 0;           /* FAT entries (fat_sz*512/4) */
static uint32_t vol_total    = 0;           /* drive sectors (IDENTIFY) */
static uint32_t spc          = 8;           /* sectors per cluster */

static uint32_t clus_lba(uint32_t c) { return data_start + (c - 2) * spc; }

uint32_t fat_cluster_size(void) { return spc * 512; }
uint32_t fat_disk_sectors(void) { return vol_total; }

/* ---------- FAT access ---------- */
uint32_t fat_get(uint32_t c) {
    if (c < 2 || c >= max_clus) return FAT_EOC;
    uint32_t off = c * 4;
    uint32_t v = (uint32_t)fat_cache[off]
               | ((uint32_t)fat_cache[off + 1] << 8)
               | ((uint32_t)fat_cache[off + 2] << 16)
               | ((uint32_t)fat_cache[off + 3] << 24);
    return v & 0x0FFFFFFF;
}

/* ---- write-back cache -------------------------------------------------
 * The whole FAT #1 is cached in RAM.  Writing it back on every change
 * meant two full-table flushes per file (up to 4 MiB each on a large
 * volume).  Instead each modified 512-byte sector is marked dirty and a
 * flush writes only the dirty runs, to both FAT copies.  A run is forced
 * once 64 sectors are pending so a crash cannot lose too much. */

static void fat_flush(void);

#define FAT_DIRTY_SECTORS (FAT_CACHE_MAX / 512u)
static uint8_t  fat_dirty[FAT_DIRTY_SECTORS / 8u];
static uint32_t fat_dirty_count;
static int      fat_flushing;

static inline int dirty_test(uint32_t sec) {
    if (sec >= FAT_DIRTY_SECTORS) return 0;
    return (fat_dirty[sec >> 3] >> (sec & 7)) & 1;
}
static inline void dirty_set(uint32_t sec) {
    if (sec >= FAT_DIRTY_SECTORS) return;
    uint8_t bit = (uint8_t)(1u << (sec & 7));
    if (!(fat_dirty[sec >> 3] & bit)) {
        fat_dirty[sec >> 3] |= bit;
        fat_dirty_count++;
    }
}
static void dirty_mark_all(void) {
    for (uint32_t i = 0; i < sizeof(fat_dirty); i++) fat_dirty[i] = 0xFF;
    fat_dirty_count = FAT_DIRTY_SECTORS;
}

static void dirty_clear_all(void) {
    for (uint32_t i = 0; i < sizeof(fat_dirty); i++) fat_dirty[i] = 0;
    fat_dirty_count = 0;
}

static void fat_set(uint32_t c, uint32_t v);

/* Phase 5d test hook: open a transaction and journal-write a FAT sector
 * that marks one free cluster as EOC, then return WITHOUT committing.
 * Powering off at this point must leave the on-disk FAT untouched so the
 * next mount rolls the sector back.  The in-memory cache is deliberately
 * not updated, so nothing downstream depends on the fake allocation. */
int fat_debug_journal_bump(void) {
    uint32_t c = 0;
    for (uint32_t i = 3; i < max_clus; i++)
        if (fat_get(i) == 0) { c = i; break; }
    if (!c) return -1;

    uint32_t off = c * 4u;
    uint32_t lba = part_start + RESERVED + off / 512u;
    uint8_t buf[512];
    if (block_read(lba, 1, buf) != 0) return -1;
    uint32_t in = off % 512u;
    buf[in] = 0xFF; buf[in + 1] = 0xFF; buf[in + 2] = 0xFF; buf[in + 3] = 0x0F;

    journal_begin();
    if (journal_write(lba, 1, buf) != 0) { journal_end(0); return -1; }
    /* intentionally no journal_end(): the header stays ACTIVE */
    return (int)c;
}

/* Public wrapper for fsck: clear one cluster slot in the cache. */
void fat_release(uint32_t c) { fat_set(c, 0); }

static void fat_set(uint32_t c, uint32_t v) {
    if (c < 2 || c >= max_clus) return;
    uint32_t off = c * 4;
    fat_cache[off]     = (uint8_t)(v & 0xFF);
    fat_cache[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    fat_cache[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    fat_cache[off + 3] = (uint8_t)((v >> 24) & 0x0F);
    dirty_set(off / 512u);
    if (fat_dirty_count > 64) fat_flush();
}

/* write the dirty runs of one FAT copy */
static void write_fat_region(uint32_t start) {
    uint32_t s = 0;
    while (s < fat_sz) {
        if (!dirty_test(s)) { s++; continue; }
        uint32_t e = s;
        while (e < fat_sz && dirty_test(e) && (e - s) < 128) e++;
        uint32_t n = e - s;
        journal_write(start + s, n, fat_cache + s * 512);
        s = e;
    }
}

static int read_fat_region(void) {
    uint32_t done = 0;
    while (done < fat_sz) {
        uint32_t n = fat_sz - done;
        if (n > 128) n = 128;
        if (block_read(part_start + RESERVED + done, (uint8_t)n,
                             fat_cache + done * 512) != 0) return -1;
        done += n;
    }
    dirty_clear_all();
    return 0;
}

static void fat_flush(void) {
    if (fat_flushing) return;
    if (!fat_dirty_count) return;
    fat_flushing = 1;
    /* Both FAT copies belong to the same logical update: one transaction
     * keeps them consistent even if the machine dies mid-flush. */
    journal_begin();
    write_fat_region(part_start + RESERVED);           /* FAT #1 */
    write_fat_region(part_start + RESERVED + fat_sz);  /* FAT #2 */
    journal_end(1);
    dirty_clear_all();
    fat_flushing = 0;
}

/* flush the cached FAT to both copies (needed after out-of-band changes
 * such as freeing a directory chain during rm -r) */
void fat_sync(void) { fat_flush(); }

uint32_t fat_alloc(void) {
    uint32_t start = (next_free >= 3 && next_free < max_clus) ? next_free : 3;
    for (uint32_t c = start; c < max_clus; c++)
        if (fat_get(c) == 0) { fat_set(c, FAT_EOC); next_free = c + 1; return c; }
    for (uint32_t c = 3; c < start; c++)
        if (fat_get(c) == 0) { fat_set(c, FAT_EOC); next_free = c + 1; return c; }
    return 0;                                  /* disk full */
}

void fat_free_chain(uint32_t clus) {
    uint32_t c = clus;
    while (c >= 2 && c < max_clus && fat_get(c) != FAT_EOC) {
        uint32_t n = fat_get(c);
        fat_set(c, 0);
        c = n;
    }
    if (c >= 2 && c < max_clus) fat_set(c, 0);
    fat_flush();
}

int fat_read_cluster(uint32_t clus, uint8_t *out) {
    if (clus < 2) return -1;
    return block_read(clus_lba(clus), (uint8_t)spc, out);
}

int fat_write_cluster(uint32_t clus, const uint8_t *buf) {
    if (clus < 2) return -1;
    return block_write(clus_lba(clus), (uint8_t)spc, buf);
}

/* ---------- names ---------- */
void fat_name83(const char *name, uint8_t out[11]) {
    for (int i = 0; i < 11; i++) out[i] = ' ';
    const char *dot = 0;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    int nlen = dot ? (int)(dot - name) : slen_(name);
    if (nlen > 8) nlen = 8;
    for (int i = 0; i < nlen; i++) out[i] = (uint8_t)upper_(name[i]);
    if (dot) {
        const char *e = dot + 1;
        int el = slen_(e);
        if (el > 3) el = 3;
        for (int i = 0; i < el; i++) out[8 + i] = (uint8_t)upper_(e[i]);
    }
}

void fat_name_show(const uint8_t *n83, char *out) {
    int o = 0;
    for (int i = 0; i < 8 && n83[i] != ' '; i++) out[o++] = lower_(n83[i]);
    int ext = 0;
    for (int i = 8; i < 11 && n83[i] != ' '; i++) {
        if (!ext) { out[o++] = '.'; ext = 1; }
        out[o++] = lower_(n83[i]);
    }
    out[o] = 0;
}

static int name83_eq(const uint8_t *a, const uint8_t *b) {
    for (int i = 0; i < 11; i++) if (a[i] != b[i]) return 0;
    return 1;
}

static void dent_init(struct dent *d, const uint8_t *name83,
                      uint8_t attr, uint32_t clus, uint32_t size);
static int  name83_dot(const uint8_t *n83, int *is_dotdot);

/* ---------- long file names (VFAT) ------------------------------------
 * A long name is stored as N 32-byte entries immediately before the 8.3
 * entry, in reverse sequence order, 13 UTF-16 units each, with a checksum
 * of the short name.  Readers keep a small state buffer while walking a
 * directory; the writer below never splits an LFN across a cluster, which
 * simplifies deletion (all entries of one file live in one cluster).
 */
#define LFN_MAX_CHARS 255

static char    lfn_name[LFN_MAX_CHARS + 1];
static uint8_t lfn_sum;
static int     lfn_seen;

static uint8_t lfn_checksum(const uint8_t *n83) {
    uint8_t s = 0;
    for (int i = 0; i < 11; i++)
        s = (uint8_t)(((s & 1) << 7) + (s >> 1) + n83[i]);
    return s;
}

static void lfn_reset(void) {
    /* Clear the whole buffer, not just the first byte: a shorter name that
     * follows a longer one must not inherit the old tail if its terminator
     * lands outside the assembled range. */
    memz(lfn_name, sizeof(lfn_name));
    lfn_sum = 0;
    lfn_seen = 0;
}

static void lfn_add(const uint8_t *e) {
    static const uint8_t off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    int seq = e[0] & 0x1F;
    if (seq < 1 || seq > 20) return;
    int base = (seq - 1) * 13;
    for (int k = 0; k < 13; k++) {
        int idx = base + k;
        if (idx >= LFN_MAX_CHARS) break;
        uint16_t ch = (uint16_t)((uint16_t)e[off[k]] | ((uint16_t)e[off[k] + 1] << 8));
        if (ch == 0x0000 || ch == 0xFFFF) {
            lfn_name[idx] = 0;           /* terminator / padding at the tail */
        } else {
            lfn_name[idx] = (char)(ch < 0x80 ? ch : '?');
        }
    }
    lfn_sum = e[13];
    lfn_seen = 1;
}

/* long name belonging to short entry n83, or NULL when it has none */
static const char *lfn_lookup(const uint8_t *n83) {
    if (!lfn_seen || lfn_sum != lfn_checksum(n83) || !lfn_name[0]) return 0;
    return lfn_name;
}

/* Reject long names that contain control bytes.  Such an entry is corrupt
 * (a stale/incomplete LFN run, or a name written by an old installer), and
 * printing it is what makes `ls` look like乱码.  Falling back to the 8.3
 * spelling always yields something printable. */
static int name_is_printable(const char *s) {
    if (!s || !*s) return 0;
    for (int i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == 0x7F) return 0;
    }
    return 1;
}

static void entry_display_name(const uint8_t *n83, char *out, int max) {
    const char *l = lfn_lookup(n83);
    if (l && name_is_printable(l)) {
        int i = 0;
        while (l[i] && i < max - 1) { out[i] = l[i]; i++; }
        out[i] = 0;
        return;
    }
    fat_name_show(n83, out);
}

static char lc_(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static int name_eq_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (lc_(*a) != lc_(*b)) return 0;
        a++; b++;
    }
    return *a == 0 && *b == 0;
}

/* public: walk a directory, reporting display names (LFN when present) */
int fat_iterate(uint32_t dirclus,
                int (*cb)(const char *name, const uint8_t *n83, uint8_t attr,
                          uint32_t clus, uint32_t size, void *ud),
                void *ud) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    int per = (int)(spc * 512 / DENT_SIZE);
    uint32_t c = dirclus;
    lfn_reset();
    while (c >= 2 && c < max_clus) {
        if (fat_read_cluster(c, buf) != 0) return -1;
        for (int i = 0; i < per; i++) {
            uint8_t *en = buf + i * DENT_SIZE;
            if (en[0] == 0x00) return 0;                 /* end of directory */
            if (en[0] == 0xE5) { lfn_reset(); continue; }
            if (en[11] == 0x0F) { lfn_add(en); continue; }
            if (en[11] & 0x08) { lfn_reset(); continue; }
            char disp[LFN_MAX_CHARS + 1];
            entry_display_name(en, disp, sizeof(disp));
            uint32_t clus = ((uint32_t)(en[20] | (en[21] << 8)) << 16)
                          | (uint32_t)(en[26] | (en[27] << 8));
            uint32_t sz = (uint32_t)en[28] | ((uint32_t)en[29] << 8)
                        | ((uint32_t)en[30] << 16) | ((uint32_t)en[31] << 24);
            int stop = cb(disp, en, en[11], clus, sz, ud);
            lfn_reset();
            if (stop) return 0;
        }
        uint32_t n = fat_get(c);
        if (n == FAT_EOC) break;
        c = n;
    }
    return 0;
}

struct lookup_ctx {
    const char  *want;
    const uint8_t *want83;
    fat_dirent_t *out;
    int found;
};

static int lookup_cb(const char *name, const uint8_t *n83, uint8_t attr,
                     uint32_t clus, uint32_t size, void *ud) {
    struct lookup_ctx *c = (struct lookup_ctx *)ud;
    if (name_eq_ci(name, c->want)) { /* exact display name */ }
    else {
        /* Accept the raw 8.3 spelling only for entries that have no long
         * name -- otherwise "my notes.txt" could resolve to a different
         * file whose generated short name happens to match. */
        char shown[16];
        fat_name_show(n83, shown);
        int has_lfn = !name_eq_ci(shown, name);
        if (has_lfn || !name83_eq(n83, c->want83)) return 0;
    }
    c->out->attr = attr;
    c->out->cluster = clus;
    c->out->size = size;
    memcpy_(c->out->name83, n83, 11);
    {   /* keep the display name so callers can tell a long name from the
         * truncated 8.3 spelling (see fs_entry_name) */
        int i = 0;
        while (name[i] && i < (int)sizeof(c->out->disp) - 1) {
            c->out->disp[i] = name[i];
            i++;
        }
        c->out->disp[i] = 0;
    }
    c->found = 1;
    return 1;
}

/* resolve `name` (8.3 or long) inside dirclus */
int fat_lookup_name(uint32_t dirclus, const char *name, fat_dirent_t *out) {
    if (!name || !*name) return -1;
    fat_dirent_t tmp;
    struct lookup_ctx c;
    c.want = name;
    c.out = out ? out : &tmp;
    c.found = 0;
    uint8_t n83[11];
    fat_name83(name, n83);
    c.want83 = n83;
    /* dot entries are handled by fat_lookup()'s special case */
    int dotdot;
    if (name83_dot(n83, &dotdot)) return fat_lookup(dirclus, n83, out);
    if (fat_iterate(dirclus, lookup_cb, &c) != 0) return -1;
    return c.found ? 0 : -1;
}

/* ---------- short-name generation ------------------------------------ */
static int name_is_83(const char *name) {
    int base = 0, ext = 0, i = 0;
    for (; name[i] && name[i] != '.'; i++, base++) {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
    }
    if (base == 0 || base > 8) return 0;
    if (name[i] == '.') {
        i++;
        for (; name[i]; i++, ext++) {
            char c = name[i];
            if (c == '.') return 0;
            if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-')) return 0;
        }
        if (ext == 0 || ext > 3) return 0;
    }
    return 1;
}

/* "base~N.ext": 6+~+1 digit for N<10, 5+~+2 digits above */
static void mangled_name(const char *name, int n, uint8_t out[11]) {
    char base[8];
    int b = 0;
    const char *dot = 0;
    for (const char *p = name; *p; p++) if (*p == '.') dot = p;
    int blen = dot ? (int)(dot - name) : slen_(name);
    for (int i = 0; i < blen; i++) {
        char c = upper_(name[i]);
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            c = '_';
        base[b++] = c;
        if (b >= (int)sizeof(base)) break;
    }
    char digits[3];
    int nd = 0, v = n;
    char rev[3]; int t = 0;
    while (v > 0 && t < 3) { rev[t++] = (char)('0' + v % 10); v /= 10; }
    while (t > 0) digits[nd++] = rev[--t];

    for (int i = 0; i < 11; i++) out[i] = ' ';
    int keep = 8 - 1 - nd;                  /* room for base + '~' + digits */
    for (int i = 0; i < keep; i++)
        out[i] = (i < b) ? (uint8_t)base[i] : (uint8_t)'_';
    out[keep] = '~';
    for (int i = 0; i < nd; i++) out[keep + 1 + i] = (uint8_t)digits[i];
    if (dot) {
        const char *e = dot + 1;
        for (int i = 0; i < 3 && e[i]; i++) {
            char c = upper_(e[i]);
            if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) c = '_';
            out[8 + i] = (uint8_t)c;
        }
    }
}

/* pick a free 8.3 name for `name` in `parent` */
static int build_short_name(uint32_t parent, const char *name, uint8_t out[11]) {
    fat_dirent_t tmp;
    if (name_is_83(name)) {
        fat_name83(name, out);
        if (fat_lookup(parent, out, &tmp) != 0) return 0;
    }
    for (int n = 1; n < 1000; n++) {
        mangled_name(name, n, out);
        if (fat_lookup(parent, out, &tmp) != 0) return 0;
    }
    return -1;
}

/* build the LFN entry run for `name`; returns entry count */
static int build_lfn(const char *name, const uint8_t n83[11], uint8_t ents[][32], int max) {
    static const uint8_t off[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };
    int len = slen_(name);
    if (len > LFN_MAX_CHARS) len = LFN_MAX_CHARS;
    int n = (len + 12) / 13;
    if (n < 1) n = 1;
    if (n > max) n = max;
    uint8_t sum = lfn_checksum(n83);
    for (int e = 0; e < n; e++) {
        uint8_t *d = ents[e];
        memz(d, 32);
        int seq = n - e;                    /* first entry carries the tail */
        d[0] = (uint8_t)(seq | (e == 0 ? 0x40 : 0));
        d[11] = 0x0F;
        d[12] = 0;
        d[13] = sum;
        for (int k = 0; k < 13; k++) {
            int ci = (seq - 1) * 13 + k;
            uint16_t ch;
            if (ci < len)            ch = (uint8_t)name[ci];
            else if (ci == len)      ch = 0x0000;
            else                     ch = 0xFFFF;
            d[off[k]] = (uint8_t)(ch & 0xFF);
            d[off[k] + 1] = (uint8_t)(ch >> 8);
        }
    }
    return n;
}

/* append N contiguous 32-byte entries, extending the directory if needed */
static int dir_add_entries(uint32_t dirclus, const uint8_t ents[][32], int n) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    int per = (int)(spc * 512 / DENT_SIZE);
    uint32_t c = dirclus, last = 0;
    while (c >= 2 && c < max_clus) {
        last = c;
        if (fat_read_cluster(c, buf) != 0) return -1;
        for (int i = 0; i + n <= per; i++) {
            int free_run = 1;
            for (int k = 0; k < n; k++) {
                uint8_t f = buf[(i + k) * DENT_SIZE];
                if (f != 0x00 && f != 0xE5) { free_run = 0; break; }
            }
            if (!free_run) continue;
            for (int k = 0; k < n; k++)
                memcpy_(&buf[(i + k) * DENT_SIZE], ents[k], DENT_SIZE);
            return fat_write_cluster(c, buf);
        }
        uint32_t nx = fat_get(c);
        if (nx == FAT_EOC) break;
        c = nx;
    }
    uint32_t nc = fat_alloc();
    if (!nc) return -1;
    if (last) fat_set(last, nc);
    memz(buf, sizeof(buf));
    for (int k = 0; k < n; k++) memcpy_(&buf[k * DENT_SIZE], ents[k], DENT_SIZE);
    return fat_write_cluster(nc, buf);
}

/* create a file or directory by display name (LFN when the name needs it) */
int fat_create(uint32_t parent, const char *name, uint8_t attr) {
    if (!name || !*name) return -1;
    fat_dirent_t tmp;
    if (fat_lookup_name(parent, name, &tmp) == 0) return -1;   /* exists */

    uint8_t n83[11];
    if (build_short_name(parent, name, n83) != 0) return -1;

    uint8_t ents[21][32];
    int n = 0;
    char rendered[16];
    fat_name_show(n83, rendered);
    if (!name_eq_ci(rendered, name))
        n = build_lfn(name, n83, ents, 20);

    uint32_t nc = fat_alloc();
    if (!nc) return -1;

    static uint8_t cbuf[FAT_CLUSTER_SZ_MAX];
    memz(cbuf, sizeof(cbuf));
    if (attr & FAT_ATTR_DIR) {
        uint8_t dn[11], ddn[11];
        for (int i = 0; i < 11; i++) { dn[i] = ' '; ddn[i] = ' '; }
        dn[0] = '.'; ddn[0] = '.'; ddn[1] = '.';
        dent_init((struct dent *)cbuf, dn, FAT_ATTR_DIR, nc, 0);
        dent_init((struct dent *)(cbuf + DENT_SIZE), ddn, FAT_ATTR_DIR, parent, 0);
    }
    if (fat_write_cluster(nc, cbuf) != 0) { fat_set(nc, 0); return -1; }

    struct dent de;
    dent_init(&de, n83, attr, nc, 0);
    memcpy_(ents[n], &de, 32);
    n++;
    if (dir_add_entries(parent, (const uint8_t (*)[32])ents, n) != 0) {
        fat_free_chain(nc);
        return -1;
    }
    fat_flush();
    return 0;
}

/* delete a directory entry (long name or 8.3) and release its chain */
/* Remove a directory entry.  `free_chain` releases the cluster chain that
 * the entry points at; a rename passes 0 because the same chain is now owned
 * by the freshly created destination entry. */
static int unlink_ex(uint32_t dirclus, const char *name, int free_chain) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    int per = (int)(spc * 512 / DENT_SIZE);
    uint32_t c = dirclus;
    uint8_t n83[11];
    fat_name83(name, n83);
    lfn_reset();
    while (c >= 2 && c < max_clus) {
        if (fat_read_cluster(c, buf) != 0) return -1;
        for (int i = 0; i < per; i++) {
            uint8_t *en = buf + i * DENT_SIZE;
            if (en[0] == 0x00) return -1;
            if (en[0] == 0xE5) { lfn_reset(); continue; }
            if (en[11] == 0x0F) { lfn_add(en); continue; }
            if (en[11] & 0x08) { lfn_reset(); continue; }

            char disp[LFN_MAX_CHARS + 1];
            entry_display_name(en, disp, sizeof(disp));
            if (name_eq_ci(disp, name) || name83_eq(en, n83)) {
                uint8_t attr = en[11];
                uint32_t clus = ((uint32_t)(en[20] | (en[21] << 8)) << 16)
                              | (uint32_t)(en[26] | (en[27] << 8));
                en[0] = 0xE5;                       /* short entry gone */
                for (int j = i - 1; j >= 0; j--) {  /* and its LFN run */
                    uint8_t *p = buf + j * DENT_SIZE;
                    if (p[11] != 0x0F) break;
                    p[0] = 0xE5;
                }
                if (fat_write_cluster(c, buf) != 0) return -1;
                if (free_chain && !(attr & FAT_ATTR_DIR) && clus >= 2)
                    fat_free_chain(clus);
                fat_flush();
                return 0;
            }
            lfn_reset();
        }
        uint32_t nx = fat_get(c);
        if (nx == FAT_EOC) break;
        c = nx;
    }
    return -1;
}

int fat_unlink(uint32_t dirclus, const char *name) {
    return unlink_ex(dirclus, name, 1);
}

/* Drop the entry but keep its data clusters: used by fs_rename(), where the
 * destination entry already points at the same chain. */
int fat_unlink_keep(uint32_t dirclus, const char *name) {
    return unlink_ex(dirclus, name, 0);
}

struct count_ctx { int n; };

static int count_cb(const char *name, const uint8_t *n83, uint8_t attr,
                    uint32_t clus, uint32_t size, void *ud) {
    (void)name; (void)attr; (void)clus; (void)size;
    struct count_ctx *c = (struct count_ctx *)ud;
    if (n83[0] == '.') return 0;           /* "." and ".." */
    c->n++;
    return 0;
}

int fat_dir_is_empty(uint32_t clus) {
    struct count_ctx c;
    c.n = 0;
    if (fat_iterate(clus, count_cb, &c) != 0) return 0;
    return c.n == 0;
}

/* free-space accounting */
uint32_t fat_total_clusters(void) { return vol_clusters; }

uint32_t fat_free_clusters(void) {
    uint32_t n = 0;
    for (uint32_t c = 2; c < max_clus && c < vol_clusters + 2; c++)
        if (fat_get(c) == 0) n++;
    return n;
}

/* copy one file to a new entry in dst_parent (streamed, no RAM cap) */
int fat_copy(uint32_t src_clus, uint32_t size, uint32_t dst_parent, const char *dst_name) {
    if (fat_create(dst_parent, dst_name, FAT_ATTR_FILE) != 0) return -1;
    fat_dirent_t de;
    if (fat_lookup_name(dst_parent, dst_name, &de) != 0) return -1;
    uint32_t csz = spc * 512;
    uint32_t sc = src_clus, dc = de.cluster, done = 0;
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];

    while (done < size) {
        if (sc < 2 || sc >= max_clus) return -1;
        if (fat_read_cluster(sc, buf) != 0) return -1;
        uint32_t take = (size - done) < csz ? (size - done) : csz;
        if (take < csz) memz(buf + take, (int)(csz - take));
        if (fat_write_cluster(dc, buf) != 0) return -1;
        done += take;
        if (done < size) {
            uint32_t nc = fat_alloc();
            if (!nc) return -1;
            fat_set(dc, nc);
            dc = nc;
            sc = fat_get(sc);
        }
    }
    fat_set(dc, FAT_EOC);
    if (fat_update_entry(dst_parent, de.name83, de.cluster, done) != 0) return -1;
    fat_flush();
    return 0;
}

/* is this an 8.3 "." or ".." name? */
static int name83_dot(const uint8_t *n83, int *is_dotdot) {
    if (n83[0] == '.') {
        if (n83[1] == ' ') { *is_dotdot = 0; return 1; }
        if (n83[1] == '.' && n83[2] == ' ') { *is_dotdot = 1; return 1; }
    }
    return 0;
}

/* ---------- directory walking ---------- */
static int dir_walk(uint32_t dirclus,
                    int (*cb)(struct dent *, void *), void *arg) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    uint32_t c = dirclus;
    int per = (int)(spc * 512 / DENT_SIZE);
    while (c >= 2 && c < max_clus) {
        if (fat_read_cluster(c, buf) != 0) return 1;
        for (int i = 0; i < per; i++) {
            struct dent *e = (struct dent *)(buf + i * DENT_SIZE);
            if (e->name[0] == 0x00) return 1;      /* end of directory */
            if (e->name[0] == 0xE5) continue;      /* deleted */
            if (e->attr == 0x0F) continue;         /* LFN entry */
            if (e->attr & 0x08) continue;          /* volume label */
            if (cb(e, arg) == 0) return 0;
        }
        uint32_t n = fat_get(c);
        if (n == FAT_EOC) break;
        c = n;
    }
    return 1;
}

struct find_arg { const uint8_t *n83; fat_dirent_t *out; int found; };

static int find_cb(struct dent *e, void *p) {
    struct find_arg *a = (struct find_arg *)p;
    if (name83_eq(e->name, a->n83)) {
        a->out->attr = e->attr;
        a->out->cluster = ((uint32_t)e->clus_hi << 16) | e->clus_lo;
        a->out->size = e->size;
        memcpy_(a->out->name83, e->name, 11);
        a->found = 1;
        return 0;                                  /* stop */
    }
    return 1;
}

int fat_lookup(uint32_t dirclus, const uint8_t *name83, fat_dirent_t *out) {
    int dotdot;
    if (name83_dot(name83, &dotdot)) {
        struct find_arg a;
        a.n83 = name83; a.out = out; a.found = 0;
        dir_walk(dirclus, find_cb, &a);
        if (!a.found && out) {
            out->attr = FAT_ATTR_DIR;
            out->cluster = dirclus;
            out->size = 0;
        }
        return 0;
    }
    struct find_arg a;
    a.n83 = name83; a.out = out; a.found = 0;
    dir_walk(dirclus, find_cb, &a);
    return a.found ? 0 : -1;
}

/* write a raw entry into dir at the first free slot (0x00 or 0xE5);
 * extends the directory with a new cluster if needed. */
static int dir_write_dent(uint32_t dirclus, const struct dent *nd) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    uint32_t c = dirclus, last = 0;
    int per = (int)(spc * 512 / DENT_SIZE);
    while (c >= 2 && c < max_clus) {
        last = c;
        if (fat_read_cluster(c, buf) != 0) return -1;
        for (int i = 0; i < per; i++) {
            struct dent *e = (struct dent *)(buf + i * DENT_SIZE);
            if (e->name[0] == 0x00 || e->name[0] == 0xE5) {
                memcpy_(e, nd, DENT_SIZE);
                /* Only the sector holding this entry changes; journal it so
                 * a crash cannot leave a half-written directory. */
                {
                    uint32_t off = (uint32_t)i * DENT_SIZE;
                    uint32_t lba = clus_lba(c) + off / 512u;
                    int wr;
                    journal_begin();
                    wr = journal_write(lba, 1, buf + (off / 512u) * 512u);
                    journal_end(wr == 0);
                    return wr;
                }
            }
        }
        uint32_t n = fat_get(c);
        if (n == FAT_EOC) break;
        c = n;
    }
    /* extend directory */
    uint32_t nc = fat_alloc();
    if (!nc) return -1;
    if (last) fat_set(last, nc);               /* flush deferred to caller */
    memz(buf, sizeof(buf));
    memcpy_(buf, nd, DENT_SIZE);
    if (fat_write_cluster(nc, buf) != 0) return -1;
    return 0;
}

static void dent_init(struct dent *d, const uint8_t *name83,
                      uint8_t attr, uint32_t clus, uint32_t size) {
    memz(d, sizeof(*d));
    memcpy_(d->name, name83, 11);
    d->attr = attr;
    d->clus_lo = (uint16_t)(clus & 0xFFFF);
    d->clus_hi = (uint16_t)(clus >> 16);
    d->size = size;
}

int fat_mkdir(uint32_t parent, const uint8_t *name83) {
    fat_dirent_t tmp;
    if (fat_lookup(parent, name83, &tmp) == 0) return -1;   /* exists */

    uint32_t nc = fat_alloc();
    if (!nc) return -1;

    /* new directory: "." and ".." entries */
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    memz(buf, sizeof(buf));
    uint8_t dotname[11], dotdotname[11];
    for (int i = 0; i < 11; i++) { dotname[i] = ' '; dotdotname[i] = ' '; }
    dotname[0] = '.'; dotdotname[0] = '.'; dotdotname[1] = '.';
    struct dent *d0 = (struct dent *)buf;
    struct dent *d1 = (struct dent *)(buf + DENT_SIZE);
    dent_init(d0, dotname, FAT_ATTR_DIR, nc, 0);
    dent_init(d1, dotdotname, FAT_ATTR_DIR, parent, 0);
    if (fat_write_cluster(nc, buf) != 0) return -1;

    struct dent de;
    dent_init(&de, name83, FAT_ATTR_DIR, nc, 0);
    if (dir_write_dent(parent, &de) != 0) return -1;
    fat_flush();
    return 0;
}

int fat_mkfile(uint32_t parent, const uint8_t *name83, uint32_t size) {
    fat_dirent_t tmp;
    if (fat_lookup(parent, name83, &tmp) == 0) return -1;

    uint32_t nc = fat_alloc();
    if (!nc) return -1;
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    memz(buf, sizeof(buf));
    fat_write_cluster(nc, buf);

    struct dent de;
    dent_init(&de, name83, FAT_ATTR_FILE, nc, size);
    if (dir_write_dent(parent, &de) != 0) return -1;
    fat_flush();
    return 0;
}

int fat_update_entry(uint32_t dirclus, const uint8_t *name83,
                     uint32_t cluster, uint32_t size) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    uint32_t c = dirclus;
    int per = (int)(spc * 512 / DENT_SIZE);
    while (c >= 2 && c < max_clus) {
        if (fat_read_cluster(c, buf) != 0) return -1;
        for (int i = 0; i < per; i++) {
            struct dent *e = (struct dent *)(buf + i * DENT_SIZE);
            if (e->name[0] == 0x00) return -1;
            if (e->name[0] == 0xE5) continue;
            if (e->attr == 0x0F || (e->attr & 0x08)) continue;
            if (name83_eq(e->name, name83)) {
                e->clus_lo = (uint16_t)(cluster & 0xFFFF);
                e->clus_hi = (uint16_t)(cluster >> 16);
                e->size = size;
                return fat_write_cluster(c, buf);
            }
        }
        uint32_t n = fat_get(c);
        if (n == FAT_EOC) break;
        c = n;
    }
    return -1;
}

/* ---------- file data ---------- */
int fat_read_file(uint32_t clus, uint32_t size, char *out) {
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];
    uint32_t c = clus, got = 0;
    uint32_t csz = spc * 512;
    if (size == 0) { out[0] = 0; return 0; }
    while (c >= 2 && c < max_clus) {
        if (fat_read_cluster(c, buf) != 0) return -1;
        uint32_t take = (size - got) < csz ? (size - got) : csz;
        memcpy_(out + got, buf, take);
        got += take;
        if (got >= size) break;
        uint32_t n = fat_get(c);
        if (n == FAT_EOC) break;
        c = n;
    }
    out[got] = 0;
    return 0;
}

int fat_write_file(uint32_t clus, const char *data, uint32_t size) {
    uint32_t csz = spc * 512;
    uint32_t need = (size == 0) ? 1 : ((size + csz - 1) / csz);
    uint32_t c = (clus >= 2) ? clus : 0;
    uint32_t prev = 0;
    static uint8_t buf[FAT_CLUSTER_SZ_MAX];

    for (uint32_t i = 0; i < need; i++) {
        memz(buf, sizeof(buf));
        uint32_t off = i * csz;
        uint32_t take = (size > off) ? ((size - off) < csz ? (size - off) : csz) : 0;
        if (take) memcpy_(buf, data + off, take);

        if (c < 2 || c >= max_clus) {           /* need a fresh cluster */
            uint32_t nc = fat_alloc();
            if (!nc) return -1;
            if (prev) fat_set(prev, nc);
            c = nc;                              /* always advance to the fresh cluster */
            if (fat_write_cluster(c, buf) != 0) return -1;
        } else {
            if (fat_write_cluster(c, buf) != 0) return -1;
        }
        prev = c;
        c = fat_get(c);
    }

    /* truncate the rest of the old chain */
    while (c >= 2 && c < max_clus && fat_get(c) != FAT_EOC) {
        uint32_t n = fat_get(c);
        fat_set(c, 0);
        c = n;
    }
    if (c >= 2 && c < max_clus) fat_set(c, 0);
    if (prev) fat_set(prev, FAT_EOC);
    fat_flush();
    return 0;
}

/* ---------- probe ---------- */
uint32_t fat_root(void) { return root_clus; }

/* Why the last fat_mount_at() failed.  The shell prints this instead of a
 * bare "no FAT32 volume", which is what made a FAT16 / NTFS / blank SATA
 * disk look like "the disk is not supported" with no way to tell why. */
static char mount_err[72];

static int mfail(const char *msg) {
    int n = 0;
    while (msg && msg[n] && n < (int)sizeof(mount_err) - 1) {
        mount_err[n] = msg[n];
        n++;
    }
    mount_err[n] = 0;
    return -1;
}

const char *fat_last_error(void) { return mount_err[0] ? mount_err : "unknown error"; }
void fat_set_error(const char *msg) { (void)mfail(msg); }
/* "unknown error" above is a *display* fallback only; callers that copy the
 * message around must use fat_has_error() so the placeholder never replaces a
 * real reason (that is exactly how `cd` ended up printing "unknown error"). */
int  fat_has_error(void)   { return mount_err[0] != 0; }
void fat_clear_error(void) { mount_err[0] = 0; }

static int oem_is(const uint8_t *dbr, const char *tag) {
    for (int i = 0; i < 8; i++)
        if (dbr[3 + i] != (uint8_t)tag[i]) return 0;
    return 1;
}

/* Does this sector look like an FSInfo record ("RRaA" ... "rrAa")? */
static int fsinfo_at(uint32_t lba) {
    uint8_t t[512];
    if (block_read(lba, 1, t) != 0) return 0;
    return t[0] == 0x52 && t[1] == 0x52 && t[2] == 0x61 && t[3] == 0x41 &&
           t[484] == 0x72 && t[485] == 0x72 && t[486] == 0x61 && t[487] == 0x41;
}

/* Volumes formatted by CatOS before the extended-BPB fix are readable by
 * CatOS but invisible to every other FAT32 driver: the whole extended BPB
 * was written 0x18 bytes too high, so there is no 0x29 boot signature, no
 * "FAT32" type string and no FSInfo pointer where a standard driver looks.
 * Rewrite just those bytes in place (boot code, BPB core 0x00..0x27 and the
 * 0xAA55 signature are preserved) so an already-installed disk becomes
 * usable again without a reformat.  Failures are ignored so a read-only
 * volume still mounts for us. */
static void bpb_repair(uint32_t part) {
    uint8_t b[512];
    int need = 0;
    uint32_t rsvd;

    if (block_read(part, 1, b) != 0) return;
    if (!(b[510] == 0x55 && b[511] == 0xAA)) return;
    if (b[0x42] != 0x29) need = 1;
    if (!(b[0x52] == 'F' && b[0x53] == 'A' && b[0x54] == 'T' &&
          b[0x55] == '3' && b[0x56] == '2')) need = 1;
    if (b[0x2C] != (uint8_t)(root_clus & 0xFF) ||
        b[0x2D] != (uint8_t)((root_clus >> 8) & 0xFF)) need = 1;
    if (!need) return;                        /* already standard */

    b[0x28] = 0x00; b[0x29] = 0x00;           /* ext_flags */
    b[0x2A] = 0x00; b[0x2B] = 0x00;           /* fs_version */
    b[0x2C] = (uint8_t)(root_clus & 0xFF);    /* root_cluster */
    b[0x2D] = (uint8_t)((root_clus >> 8) & 0xFF);
    b[0x2E] = (uint8_t)((root_clus >> 16) & 0xFF);
    b[0x2F] = (uint8_t)((root_clus >> 24) & 0xFF);
    rsvd = (uint32_t)b[0x0E] | ((uint32_t)b[0x0F] << 8);
    /* Point FSInfo at whichever reserved sector really holds one. */
    if (!fsinfo_at(part + 1)) {
        if (fsinfo_at(part + 2)) { b[0x30] = 0x02; b[0x31] = 0x00; }
        else { b[0x30] = 0x01; b[0x31] = 0x00; }
    } else { b[0x30] = 0x01; b[0x31] = 0x00; }
    if (rsvd > 6) { b[0x32] = 0x06; b[0x33] = 0x00; }
    b[0x40] = 0x80; b[0x41] = 0x00;           /* drive number */
    b[0x42] = 0x29;                           /* extended boot signature */
    b[0x43] = 0x12; b[0x44] = 0x34; b[0x45] = 0x56; b[0x46] = 0x78;
    {
        const char *vol = "CATOSVOL   ";
        const char *ft  = "FAT32   ";
        for (int i = 0; i < 11; i++) b[0x47 + i] = (uint8_t)vol[i];
        for (int i = 0; i < 8; i++)  b[0x52 + i] = (uint8_t)ft[i];
    }
    block_write(part, 1, b);

    /* Backup boot sector: the old mkfs wrote it and then zeroed it again. */
    if (rsvd > 6) {
        uint8_t bk[512];
        if (block_read(part + 6, 1, bk) == 0 &&
            !(bk[510] == 0x55 && bk[511] == 0xAA))
            block_write(part + 6, 1, b);
    }
}

/* Mount the FAT32 volume whose boot sector sits at absolute LBA `part`.
 * Split out of fat_probe() so the shell can switch between the partitions
 * that part.c discovered (/dev/hda1, /dev/hda2, ...) at run time. */
int fat_mount_at(uint32_t part) {
    uint8_t dbr[512];
    mount_err[0] = 0;

    if (part == 0 || block_total_sectors() == 0)
        return mfail("no block device");
    if (block_read(part, 1, dbr) != 0)
        return mfail("read error");
    if (!(dbr[510] == 0x55 && dbr[511] == 0xAA))
        return mfail("no boot record (blank volume?)");

    /* Identify the common non-FAT32 layouts before pretending they are
     * broken FAT32: that is what a Windows/pre-formatted SATA disk has. */
    if (oem_is(dbr, "NTFS    "))
        return mfail("NTFS volume (only FAT32 is supported)");
    if (oem_is(dbr, "EXFAT   "))
        return mfail("exFAT volume (only FAT32 is supported)");
    {
        uint16_t fatsz16 = (uint16_t)(dbr[0x16] | (dbr[0x17] << 8));
        uint16_t rootents = (uint16_t)(dbr[0x11] | (dbr[0x12] << 8));
        if (fatsz16 != 0 || rootents != 0) {
            /* cluster count decides FAT12 vs FAT16, but both are rejected */
            uint32_t tot16 = (uint32_t)(dbr[0x13] | (dbr[0x14] << 8));
            uint32_t tot32 = (uint32_t)dbr[0x20] | ((uint32_t)dbr[0x21] << 8) |
                             ((uint32_t)dbr[0x22] << 16) | ((uint32_t)dbr[0x23] << 24);
            uint32_t tot = tot16 ? tot16 : tot32;
            uint32_t ncl = tot ? tot / (dbr[0x0D] ? dbr[0x0D] : 1) : 0;
            return mfail(ncl && ncl < 4085
                         ? "FAT12 volume (only FAT32 is supported)"
                         : "FAT16 volume (only FAT32 is supported)");
        }
    }

    uint16_t bps = (uint16_t)(dbr[0x0B] | (dbr[0x0C] << 8));
    if (bps != 512) return mfail("unsupported sector size (need 512)");
    uint32_t s = dbr[0x0D];
    if (s == 0) return mfail("invalid BPB (sectors/cluster = 0)");
    uint32_t rsvd = (uint32_t)(dbr[0x0E] | (dbr[0x0F] << 8));
    uint32_t nfats = dbr[0x10];
    uint32_t fatsz = (uint32_t)dbr[0x24]
                   | ((uint32_t)dbr[0x25] << 8)
                   | ((uint32_t)dbr[0x26] << 16)
                   | ((uint32_t)dbr[0x27] << 24);
    if (fatsz == 0) return mfail("no FAT32 fields in the BPB");
    if (fatsz * 512 > FAT_CACHE_MAX)
        return mfail("FAT32 table too large to cache (>4 MiB)");
    uint32_t total32 = (uint32_t)dbr[0x20]
                     | ((uint32_t)dbr[0x21] << 8)
                     | ((uint32_t)dbr[0x22] << 16)
                     | ((uint32_t)dbr[0x23] << 24);
    /* Root cluster lives at 0x2C in every standard FAT32 volume, so read
     * that first: a Windows/ Linux formatted disk must mount.  Volumes
     * written by CatOS before the extended-BPB fix carry a second copy at
     * 0x44 (they had the whole extended BPB shifted by 0x18), so fall back
     * to it when 0x2C does not describe a plausible cluster. */
    uint32_t root = (uint32_t)dbr[0x2C]
                  | ((uint32_t)dbr[0x2D] << 8)
                  | ((uint32_t)dbr[0x2E] << 16)
                  | ((uint32_t)dbr[0x2F] << 24);
    if (root < 2 || root >= (total32 - (rsvd + nfats * fatsz)) / s + 2) {
        root = (uint32_t)dbr[0x44]
             | ((uint32_t)dbr[0x45] << 8)
             | ((uint32_t)dbr[0x46] << 16)
             | ((uint32_t)dbr[0x47] << 24);
    }
    if (root < 2) return mfail("invalid root cluster in the BPB");

    part_start = part;
    spc = s;
    fat_sz = fatsz;
    data_start = part + rsvd + nfats * fatsz;
    root_clus = root;
    max_clus = fatsz * 512 / 4;
    vol_total = total32 + part;
    vol_clusters = (total32 - (rsvd + nfats * fatsz)) / spc;

    /* Phase 5d: replay the journal BEFORE the FAT is cached.  Doing it the
     * other way round leaves the rollback invisible: the cache keeps the
     * pre-rollback bytes and the next flush would write them back. */
    journal_mount(part, rsvd);
    journal_recover();

    if (read_fat_region() != 0)
        return mfail("cannot read the FAT table");

    /* A volume formatted by an older CatOS is readable here (we know our own
     * shifted layout) but not by Windows / Linux / 7-Zip / GRUB: the
     * extended BPB they look for was never written at the canonical offsets.
     * Repair those bytes in place so an already-installed disk becomes
     * readable again without a reformat.  Failures are ignored: a read-only
     * volume still mounts for us. */
    bpb_repair(part);

    /* find first free cluster as allocation hint */
    next_free = 3;
    for (uint32_t c = 3; c < max_clus; c++)
        if (fat_get(c) == 0) { next_free = c; break; }

    return 0;
}

/* Find the first FAT32 partition in the MBR and mount it. */
int fat_probe(void) {
    uint8_t mbr[512];
    if (block_total_sectors() == 0) return mfail("no block device");
    if (block_read(0, 1, mbr) != 0) return mfail("cannot read sector 0");
    if (!(mbr[510] == 0x55 && mbr[511] == 0xAA))
        return mfail("no partition table (blank disk?)");

    int found = -1;
    for (int i = 0; i < 4; i++) {
        uint8_t *e = mbr + 446 + i * 16;
        if (e[4] == 0x0B || e[4] == 0x0C) { found = i; break; }
    }
    if (found < 0) return mfail("no FAT32 partition in the table");

    uint32_t part = (uint32_t)mbr[446 + found * 16 + 8]
                  | ((uint32_t)mbr[446 + found * 16 + 9] << 8)
                  | ((uint32_t)mbr[446 + found * 16 + 10] << 16)
                  | ((uint32_t)mbr[446 + found * 16 + 11] << 24);
    return fat_mount_at(part);
}

uint32_t fat_part_start(void) { return part_start; }
uint32_t fat_volume_clusters(void) { return vol_clusters; }

/* ---------- mkfs (geometry from the block layer) ---------- */

/* Every sector mkfs writes goes through here: a read-only disk, a disk that
 * reports more capacity than it has, or a dying controller used to produce a
 * "formatted" volume that could never be mounted, with no hint why. */
static int mwrite(uint32_t lba, uint8_t n, const void *buf) {
    if (block_write(lba, n, buf) != 0)
        return mfail("write failed (read-only disk, or it is smaller than "
                     "it reports)");
    return 0;
}

int fat_mkfs(void) {
    /* The formatter zeroes the reserved sectors, journal included. */
    journal_unmount();
    uint8_t mbr[512], sec[512];
    uint32_t i;

    fat_clear_error();                /* an old mount error is not our failure */

    /* 0) drive size.  The block layer is the only source of truth here: the
     * old code tested block_total_sectors() but never stored it, so the
     * partition size underflowed to 0xFFFFFFFF and mkfs picked a 4 MiB
     * cluster size -- far too few clusters for FAT32, which made the fresh
     * volume unmountable. */
    vol_total = block_total_sectors();
    if (vol_total < 4096u)            /* < 2 MiB cannot hold a FAT32 volume */
        return mfail("disk reports no usable capacity");
    /* Partition length = disk size minus the LBA it starts at, minus the
     * tail reservation for the boot chain.  With the 1 MiB loader gap the
     * partition begins at LBA 2048; writing the whole disk size here made the
     * BPB claim more sectors than exist, which GRUB's fat driver rejects
     * ("unknown filesystem"). */
    uint32_t part_sec = vol_total - PART_START;
    if (part_sec > KERNEL_RESERVE_SECS * 2u)
        part_sec -= KERNEL_RESERVE_SECS;

    /* pick sectors/cluster by volume size (FAT32 convention) */
    spc = 1;
    if (part_sec >= 524288u)      spc = 8;      /* >= 256 MiB */
    if (part_sec >= 16777216u)    spc = 16;     /* >= 8 GiB   */
    if (part_sec >= 33554432u)    spc = 32;     /* >= 16 GiB  */
    if (part_sec >= 67108864u)    spc = 64;     /* >= 32 GiB  */

    /* FAT size: iterate until it fits; grow SPC if it would exceed cache */
    for (;;) {
        uint32_t fatsz = 1;
        for (;;) {
            uint32_t data_sec = part_sec - RESERVED - NUM_FATS * fatsz;
            uint32_t nclus = data_sec / spc;
            uint32_t need = ((nclus + 2) * 4 + 511) / 512;
            if (need <= fatsz) break;
            fatsz = need;
        }
        if (fatsz * 512 <= FAT_CACHE_MAX) {
            fat_sz = fatsz;
            break;
        }
        if (spc < 128) {                       /* fewer clusters -> smaller FAT */
            spc *= 2;
            continue;
        }
        /* Even 64 KiB clusters do not fit the cache: cap the partition at
         * what a 4 MiB FAT can describe (~64 GiB) instead of emitting an
         * invalid sectors/cluster byte. */
        uint32_t maxc = FAT_CACHE_MAX / 4u - 8u;
        part_sec = maxc * spc + RESERVED + NUM_FATS * fatsz;
    }
    data_start = PART_START + RESERVED + NUM_FATS * fat_sz;
    root_clus = ROOT_CLUS;
    max_clus = fat_sz * 512 / 4;
    vol_clusters = (part_sec - RESERVED - NUM_FATS * fat_sz) / spc;

    /* 1) MBR with one FAT32 partition (type 0x0C) starting at LBA 2048.
     * LBA 1..2047 are left free so a GRUB core.img can be installed there. */
    memz(mbr, sizeof(mbr));
    uint8_t *pe = mbr + 446;
    pe[0] = 0x00;                 /* not bootable until GRUB stage1 is written */
    pe[4] = 0x0C;                 /* FAT32 LBA */
    pe[8]  = PART_START & 0xFF;   /* LBA start, all 4 bytes (2048 needs 0x08) */
    pe[9]  = (uint8_t)(PART_START >> 8);
    pe[10] = (uint8_t)(PART_START >> 16);
    pe[11] = (uint8_t)(PART_START >> 24);
    pe[12] = (uint8_t)(part_sec & 0xFF);
    pe[13] = (uint8_t)((part_sec >> 8) & 0xFF);
    pe[14] = (uint8_t)((part_sec >> 16) & 0xFF);
    pe[15] = (uint8_t)((part_sec >> 24) & 0xFF);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    if (mwrite(0, 1, mbr) != 0) return -1;

    /* 2) DBR / BPB */
    memz(sec, sizeof(sec));
    sec[0] = 0xEB; sec[1] = 0x58; sec[2] = 0x90;
    const char *oem = "CATOS   ";                 /* 8 chars */
    for (i = 0; i < 8; i++) sec[3 + i] = (uint8_t)oem[i];
    sec[0x0B] = 0x00; sec[0x0C] = 0x02;           /* bytes/sector = 512 */
    sec[0x0D] = (uint8_t)spc;                     /* sectors/cluster */
    sec[0x0E] = RESERVED & 0xFF; sec[0x0F] = (RESERVED >> 8) & 0xFF;
    sec[0x10] = NUM_FATS;
    sec[0x11] = 0x00; sec[0x12] = 0x00;           /* root entries = 0 (FAT32) */
    sec[0x13] = 0x00; sec[0x14] = 0x00;           /* total16 = 0 */
    sec[0x15] = 0xF8;                             /* media */
    sec[0x16] = 0x00; sec[0x17] = 0x00;           /* fatsz16 = 0 */
    sec[0x18] = 0x3F; sec[0x19] = 0x00;           /* sectors/track = 63 */
    sec[0x1A] = 0xFF; sec[0x1B] = 0x00;           /* heads = 255 */
    /* hidden sectors = partition LBA (2048 now, must write all 4 bytes) */
    sec[0x1C] = PART_START & 0xFF;
    sec[0x1D] = (uint8_t)(PART_START >> 8);
    sec[0x1E] = (uint8_t)(PART_START >> 16);
    sec[0x1F] = (uint8_t)(PART_START >> 24);
    sec[0x20] = (uint8_t)(part_sec & 0xFF);
    sec[0x21] = (uint8_t)((part_sec >> 8) & 0xFF);
    sec[0x22] = (uint8_t)((part_sec >> 16) & 0xFF);
    sec[0x23] = (uint8_t)((part_sec >> 24) & 0xFF);  /* total32 */
    sec[0x24] = (uint8_t)(fat_sz & 0xFF);
    sec[0x25] = (uint8_t)((fat_sz >> 8) & 0xFF);
    sec[0x26] = (uint8_t)((fat_sz >> 16) & 0xFF);
    sec[0x27] = (uint8_t)((fat_sz >> 24) & 0xFF);    /* fatsz32 */
    /* FAT32 extended BPB.  These are the offsets every standard driver uses
     * (mkfs.fat / Linux vfat / Windows / GRUB / 7-Zip):
     *   0x28 ext_flags, 0x2A fs_version, 0x2C root_cluster,
     *   0x30 FSInfo sector, 0x32 backup boot sector,
     *   0x40 drive number, 0x42 boot signature 0x29,
     *   0x43 volume serial, 0x47 volume label, 0x52 file-system type.
     *
     * An earlier revision wrote the same fields 0x18 bytes higher (0x40
     * ext_flags, 0x42 fs_version, 0x44 root_cluster, 0x48 FSInfo, 0x4A
     * backup, label at 0x60, type at 0x6B).  CatOS read its own layout so
     * the volume looked healthy from inside, but a standard driver found
     * root_cluster = 0, no 0x29 boot signature and no "FAT32" type string,
     * and refused to mount it.  That is exactly why an installed partition
     * was unreadable to ls / 7-Zip / Windows.  Keep exactly one copy of
     * each field, at the canonical offset. */
    sec[0x28] = 0x00; sec[0x29] = 0x00;           /* ext_flags: mirror FAT */
    sec[0x2A] = 0x00; sec[0x2B] = 0x00;           /* fs_version = 0 */
    sec[0x2C] = (uint8_t)(ROOT_CLUS & 0xFF);      /* root_cluster */
    sec[0x2D] = (uint8_t)((ROOT_CLUS >> 8) & 0xFF);
    sec[0x2E] = (uint8_t)((ROOT_CLUS >> 16) & 0xFF);
    sec[0x2F] = (uint8_t)((ROOT_CLUS >> 24) & 0xFF);
    sec[0x30] = 0x01; sec[0x31] = 0x00;           /* FSInfo at sector 1 */
    sec[0x32] = 0x06; sec[0x33] = 0x00;           /* backup boot at sector 6 */
    sec[0x40] = 0x80;                             /* physical drive number */
    sec[0x41] = 0x00;
    sec[0x42] = 0x29;                             /* extended boot signature */
    sec[0x43] = 0x12; sec[0x44] = 0x34; sec[0x45] = 0x56; sec[0x46] = 0x78;
    const char *vol = "CATOSVOL   ";              /* 11 bytes at 0x47 */
    for (i = 0; i < 11; i++) sec[0x47 + i] = (uint8_t)vol[i];
    const char *ft = "FAT32   ";                  /* 8 bytes at 0x52 */
    for (i = 0; i < 8; i++) sec[0x52 + i] = (uint8_t)ft[i];
    sec[510] = 0x55; sec[511] = 0xAA;
    if (mwrite(PART_START, 1, sec) != 0) return -1;        /* primary DBR */

    /* Read the DBR straight back: if the disk silently drops writes (frozen
     * snapshot, wrong reported geometry, write cache that never flushes) the
     * volume would mount here and vanish at the next boot. */
    {
        uint8_t chk[512];
        if (block_read(PART_START, 1, chk) != 0)
            return mfail("cannot read back the new boot sector");
        if (chk[510] != 0x55 || chk[511] != 0xAA || chk[0x0D] != (uint8_t)spc ||
            chk[0x24] != (uint8_t)(fat_sz & 0xFF) || chk[0x25] != (uint8_t)((fat_sz >> 8) & 0xFF))
            return mfail("disk does not store what was written (read-only?)");
        /* The extended BPB must be where standard drivers look for it.
         * root_cluster = 0 or a missing 0x29 signature is what made the
         * volume unreadable outside CatOS, so fail the format loudly
         * instead of producing another half-standard volume. */
        if (chk[0x2C] != (uint8_t)(ROOT_CLUS & 0xFF) || chk[0x2D] != 0 ||
            chk[0x42] != 0x29 || chk[0x52] != 'F' || chk[0x53] != 'A' ||
            chk[0x54] != 'T' || chk[0x55] != '3' || chk[0x56] != '2')
            return mfail("boot sector is not a standard FAT32 BPB "
                         "(extended fields not stored)");
    }

    /* 3) reserved sectors 3..31 = 0.  This runs *before* the backup copies
     * are written: the zero fill used to land on sector 6 right after the
     * backup boot sector had been put there, leaving a volume whose backup
     * copy was all zeros. */
    memz(sec, sizeof(sec));
    for (i = 3; i < RESERVED; i++)
        if (mwrite(PART_START + i, 1, sec) != 0) return -1;

    /* 4) FSInfo at sector 1 (and its backup at 7, per the usual layout) */
    memz(sec, sizeof(sec));
    sec[0] = 0x52; sec[1] = 0x52; sec[2] = 0x61; sec[3] = 0x41;   /* "RRaA" */
    sec[0x1E4] = 0x72; sec[0x1E5] = 0x72; sec[0x1E6] = 0x61; sec[0x1E7] = 0x41; /* "rrAa" */
    sec[0x1FC] = 0x00; sec[0x1FD] = 0x00; sec[0x1FE] = 0x55; sec[0x1FF] = 0xAA;
    if (mwrite(PART_START + 1, 1, sec) != 0) return -1;
    if (mwrite(PART_START + 7, 1, sec) != 0) return -1;

    /* 5) backup boot sector at 6: an exact copy of the primary DBR */
    if (block_read(PART_START, 1, sec) != 0)
        return mfail("cannot read back the new boot sector");
    if (mwrite(PART_START + 6, 1, sec) != 0) return -1;

    /* 6) FAT tables: cluster 0 = 0x0FFFFFF8, cluster 1 = EOC, cluster 2
     * (root) = EOC, the rest free */
    memz(fat_cache, FAT_CACHE_MAX);
    fat_cache[0] = 0xF8; fat_cache[1] = 0xFF; fat_cache[2] = 0xFF; fat_cache[3] = 0x0F;
    fat_cache[4] = 0xFF; fat_cache[5] = 0xFF; fat_cache[6] = 0xFF; fat_cache[7] = 0x0F;
    fat_cache[8] = 0xFF; fat_cache[9] = 0xFF; fat_cache[10] = 0xFF; fat_cache[11] = 0x0F;  /* root */
    /* The cache was rewritten behind write_fat_region()'s back, so nothing
     * above is marked dirty: force a full flush or a reformat would leave the
     * previous volume's cluster chains on the disk. */
    dirty_mark_all();
    write_fat_region(PART_START + RESERVED);
    write_fat_region(PART_START + RESERVED + fat_sz);
    next_free = 3;
    {
        uint8_t fat0[512];
        if (block_read(PART_START + RESERVED, 1, fat0) != 0)
            return mfail("cannot read back the FAT table");
        if (fat0[0] != 0xF8 || fat0[3] != 0x0F || fat0[10] != 0xFF)
            return mfail("FAT writes do not stick (read-only disk?)");
    }

    /* 6) root directory cluster 2: "." and ".." */
    {
        static uint8_t rbuf[FAT_CLUSTER_SZ_MAX];
        memz(rbuf, FAT_CLUSTER_SZ_MAX);
        uint8_t dotname[11], dotdotname[11];
        for (i = 0; i < 11; i++) { dotname[i] = ' '; dotdotname[i] = ' '; }
        dotname[0] = '.'; dotdotname[0] = '.'; dotdotname[1] = '.';
        struct dent *d0 = (struct dent *)rbuf;
        struct dent *d1 = (struct dent *)(rbuf + DENT_SIZE);
        dent_init(d0, dotname, FAT_ATTR_DIR, ROOT_CLUS, 0);
        dent_init(d1, dotdotname, FAT_ATTR_DIR, ROOT_CLUS, 0);
        if (mwrite(data_start, (uint8_t)spc, rbuf) != 0) return -1;  /* cluster 2 */
    }

    /* 7) standard Linux top-level directories (created inline so the FAT
     * is flushed only once at the end) */
    static const char *std_dirs[] = {
        "dev", "etc", "bin", "sbin", "lib", "usr",
        "home", "root", "tmp", "var", "proc", "sys",
        "mnt", "boot", "appdevelop"
    };
    {
        static uint8_t rbuf[FAT_CLUSTER_SZ_MAX];
        uint8_t n83[11];
        for (i = 0; i < sizeof(std_dirs) / sizeof(std_dirs[0]); i++) {
            fat_name83(std_dirs[i], n83);
            uint32_t nc = fat_alloc();
            if (!nc) break;
            memz(rbuf, sizeof(rbuf));
            uint8_t dotname[11], dotdotname[11];
            for (int k = 0; k < 11; k++) { dotname[k] = ' '; dotdotname[k] = ' '; }
            dotname[0] = '.'; dotdotname[0] = '.'; dotdotname[1] = '.';
            struct dent *d0 = (struct dent *)rbuf;
            struct dent *d1 = (struct dent *)(rbuf + DENT_SIZE);
            dent_init(d0, dotname, FAT_ATTR_DIR, nc, 0);
            dent_init(d1, dotdotname, FAT_ATTR_DIR, ROOT_CLUS, 0);
            if (fat_write_cluster(nc, rbuf) != 0) break;
            struct dent de;
            dent_init(&de, n83, FAT_ATTR_DIR, nc, 0);
            if (dir_write_dent(ROOT_CLUS, &de) != 0) break;
        }
    }
    write_fat_region(PART_START + RESERVED);           /* flush FAT #1 */
    write_fat_region(PART_START + RESERVED + fat_sz);  /* flush FAT #2 */

    /* 8) FSInfo free/next update */
    memz(sec, sizeof(sec));
    sec[0] = 0x52; sec[1] = 0x52; sec[2] = 0x61; sec[3] = 0x41;
    sec[0x1E4] = 0x72; sec[0x1E5] = 0x72; sec[0x1E6] = 0x61; sec[0x1E7] = 0x41;
    {
        uint32_t used = 1 + (uint32_t)(sizeof(std_dirs) / sizeof(std_dirs[0]));
        uint32_t freecnt = vol_clusters > used ? vol_clusters - used : 0;
        sec[0x1E8] = (uint8_t)(freecnt & 0xFF);
        sec[0x1E9] = (uint8_t)((freecnt >> 8) & 0xFF);
        sec[0x1EA] = (uint8_t)((freecnt >> 16) & 0xFF);
        sec[0x1EB] = (uint8_t)((freecnt >> 24) & 0xFF);
        sec[0x1EC] = (uint8_t)(next_free & 0xFF);
        sec[0x1ED] = (uint8_t)((next_free >> 8) & 0xFF);
        sec[0x1EE] = (uint8_t)((next_free >> 16) & 0xFF);
        sec[0x1EF] = (uint8_t)((next_free >> 24) & 0xFF);
    }
    sec[0x1FC] = 0x00; sec[0x1FD] = 0x00; sec[0x1FE] = 0x55; sec[0x1FF] = 0xAA;
    if (mwrite(PART_START + 1, 1, sec) != 0) return -1;
    return 0;
}
