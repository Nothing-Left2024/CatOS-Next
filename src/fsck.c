/* fsck.c - Phase 5b: read-only FAT32 consistency checker.
 *
 * IMPORTANT: fat_iterate() reads directories through a single static
 * cluster buffer, so it is NOT re-entrant.  The first version recursed
 * from inside its callback and the inner call clobbered the outer
 * directory data -- the walk stopped after one entry (files=0, dirs=1).
 * This version walks the tree with an explicit queue instead: only one
 * fat_iterate() is ever active.
 */
#include "fsck.h"
#include "fat.h"
#include "mm.h"

#define FSCK_QUEUE_MAX 64

typedef struct {
    fsck_stats_t *st;
    uint8_t      *seen;      /* one bit per cluster: chain already walked */
    uint32_t      total;     /* cluster count; valid numbers are 2..total+1 */
    uint32_t      queue[FSCK_QUEUE_MAX];
    int           qh, qt;
    int           overflow;
} fsck_ctx_t;

static int bit_get(const uint8_t *bm, uint32_t i) {
    return bm[i >> 3] & (1u << (i & 7));
}
static void bit_set(uint8_t *bm, uint32_t i) {
    bm[i >> 3] |= (uint8_t)(1u << (i & 7));
}

static int is_dot(const char *name) {
    if (!name) return 1;
    if (name[0] != '.') return 0;
    return name[1] == 0 || (name[1] == '.' && name[2] == 0);
}

/* Walk one cluster chain, flagging loops / bad links / cross-links. */
static void mark_chain(fsck_ctx_t *c, uint32_t start) {
    uint32_t clus = start;
    uint32_t steps = 0;

    while (clus >= 2 && clus < c->total + 2) {
        if (bit_get(c->seen, clus)) {
            /* Already owned by an earlier entry: cross-link or a loop. */
            c->st->cross_links++;
            return;
        }
        bit_set(c->seen, clus);
        c->st->used_clusters++;

        uint32_t next = fat_get(clus) & 0x0FFFFFFFu;
        if (next >= 0x0FFFFFF8u) return;                 /* end of chain */
        if (next == 0) { c->st->bad_chains++; return; }  /* points at free */
        if (++steps > c->total) { c->st->loops++; return; }
        clus = next;
    }
    if (steps > 0) c->st->bad_chains++;   /* chain left the volume */
}

/* Callback: record the entry and queue subdirectories for a later pass. */
static int collect_cb(const char *name, const uint8_t *n83, uint8_t attr,
                      uint32_t clus, uint32_t size, void *ud) {
    (void)n83; (void)size;
    fsck_ctx_t *c = (fsck_ctx_t *)ud;
    if (is_dot(name)) return 0;

    if (attr & FAT_ATTR_DIR) {
        c->st->dirs++;
        if (clus >= 2) {
            mark_chain(c, clus);
            if (c->qt < FSCK_QUEUE_MAX) c->queue[c->qt++] = clus;
            else c->overflow++;
        }
        return 0;
    }

    c->st->files++;
    if (clus >= 2) mark_chain(c, clus);
    return 0;
}

int fsck_run(fsck_stats_t *st, int repair) {
    if (!st) return -1;
    st->files = st->dirs = st->used_clusters = 0;
    st->lost_clusters = st->cross_links = st->bad_chains = st->loops = 0;
    st->repaired = 0;
    st->errors = 0;

    uint32_t total = fat_total_clusters();
    if (total < 3) return -1;

    uint32_t bytes = (total + 2 + 7) / 8;
    uint8_t *seen = (uint8_t *)kzalloc(bytes);
    if (!seen) return -1;

    fsck_ctx_t c;
    c.st = st;
    c.seen = seen;
    c.total = total;
    c.qh = 0;
    c.qt = 0;
    c.overflow = 0;

    /* Root directory first: count its chain and queue it. */
    uint32_t root = fat_root();
    mark_chain(&c, root);
    if (c.qt < FSCK_QUEUE_MAX) c.queue[c.qt++] = root;

    while (c.qh < c.qt) {
        uint32_t dir = c.queue[c.qh++];
        fat_iterate(dir, collect_cb, &c);
    }

    /* Any cluster allocated in the FAT but never reached from a directory
     * entry is a lost cluster (leaked by an interrupted create/write). */
    for (uint32_t clus = 2; clus < total + 2; clus++) {
        uint32_t v = fat_get(clus) & 0x0FFFFFFFu;
        if (v == 0) continue;                        /* free */
        if (!bit_get(seen, clus)) {
            st->lost_clusters++;
            if (repair) {
                fat_release(clus);                   /* zero the FAT slot */
                st->repaired++;
            }
        }
    }
    if (repair && st->repaired) fat_sync();

    kfree(seen);

    st->errors = (int)(st->lost_clusters + st->cross_links +
                       st->bad_chains + st->loops);
    return st->errors ? -1 : 0;
}
