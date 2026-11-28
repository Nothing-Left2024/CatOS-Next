#ifndef FSCK_H
#define FSCK_H

#include <stdint.h>

/* Phase 5b: read-only FAT32 consistency checker.
 *
 * Walks the mounted volume's directory tree, follows every cluster chain
 * and cross-checks it against the FAT.  Detects: chains that loop, chains
 * that point at a free/out-of-range cluster, two entries sharing a cluster
 * (cross-link), and clusters allocated in the FAT that no entry references
 * (lost clusters).  It never writes to the volume.
 */

typedef struct {
    uint32_t files;
    uint32_t dirs;
    uint32_t used_clusters;
    uint32_t lost_clusters;
    uint32_t cross_links;
    uint32_t bad_chains;
    uint32_t loops;
    uint32_t repaired;      /* lost clusters reclaimed when repair != 0 */
    int      errors;        /* sum of the problem counters */
} fsck_stats_t;

/* Returns 0 when the volume is consistent, -1 when `st->errors` > 0 or the
 * checker could not allocate its bitmap.
 *
 * repair != 0 reclaims lost clusters (allocated in the FAT but referenced by
 * no directory entry) by zeroing their FAT slots and syncing.  It never
 * touches a cluster that the walk reached, so live data is not at risk; the
 * only assumption is that the directory walk completed. */
int fsck_run(fsck_stats_t *st, int repair);

#endif
