#ifndef BOOTSELECT_H
#define BOOTSELECT_H

#include <stdint.h>

/* Boot selection: when the machine starts from the CD (or from a disk with
 * no usable tag), look for an already-installed CatOS on any disk and use
 * that instead of the throw-away RAM environment.  The installed volume
 * records its version in /etc/version so an older install can be reported
 * instead of silently shadowing a newer CD.
 */

typedef struct {
    int      installed;      /* 1 = a volume with /bin/sh.ce was found */
    int      disk;           /* disk index (block layer) */
    int      partition;      /* partition index within that disk */
    uint32_t part_lba;       /* absolute LBA of the volume */
    int      version;        /* /etc/version as an integer; 0 = unknown */
} bootsel_t;

/* Probe every readable disk partition for an installed CatOS.  Returns 1 and
 * fills `out` with the newest one, or 0 when nothing is installed.
 * The currently selected disk is restored before returning. */
int  bootselect_probe(bootsel_t *out);

/* Same scan, but returns EVERY installed volume (newest first) and the count.
 * `max` caps the output array; extra volumes are counted but not stored. */
int  bootselect_probe_all(bootsel_t *out, int max);

/* Human-readable version string of the RUNNING kernel ("0.20"). */
const char *bootselect_here(void);

#endif
