/* bootselect.c - find an installed CatOS volume before falling back to live. */
#include "bootselect.h"
#include "block.h"
#include "part.h"
#include "fat.h"
#include "version.h"
#include "klog.h"

const char *bootselect_here(void) { return CATOS_VERSION; }

static int parse_ver(const char *s) {
    int v = 0;
    while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); s++; }
    return v;
}

/* Does this mounted volume look like a CatOS install?  Checks /bin/sh.ce,
 * which the installer always writes, and reads /etc/version when present. */
static int volume_version(int *ver_out) {
    fat_dirent_t de, fe;
    if (fat_lookup_name(fat_root(), "bin", &de) != 0) return 0;
    if (!(de.attr & FAT_ATTR_DIR)) return 0;
    if (fat_lookup_name(de.cluster, "sh.ce", &fe) != 0) return 0;

    *ver_out = 0;
    fat_dirent_t etc;
    if (fat_lookup_name(fat_root(), "etc", &etc) == 0 &&
        (etc.attr & FAT_ATTR_DIR)) {
        fat_dirent_t vf;
        if (fat_lookup_name(etc.cluster, "version", &vf) == 0 && vf.size < 24) {
            char buf[32];
            for (uint32_t i = 0; i < sizeof(buf); i++) buf[i] = 0;
            if (fat_read_file(vf.cluster, vf.size, buf) == 0)
                *ver_out = parse_ver(buf);
        }
    }
    return 1;
}

int bootselect_probe(bootsel_t *out) {
    if (!out) return 0;
    out->installed = 0;
    out->disk = -1;
    out->partition = -1;
    out->part_lba = 0;
    out->version = 0;

    int saved = block_cur_disk();
    uint32_t saved_part = fat_part_start();   /* 0 = nothing mounted */
    int best_ver = -1, best_disk = -1, best_part = -1;
    uint32_t best_lba = 0;

    int nd = block_disk_count();
    klog_add("BOOT", nd > 0 ? "bootselect: disks present"
                            : "bootselect: no disks at all");
    for (int d = 0; d < nd; d++) {
        /* part_scan_disk() returns the NUMBER of partitions, not 0/-1;
         * treating a non-zero result as failure skipped every disk that
         * actually had a table (the symptom was "nothing installed" even
         * though the shell was already running from hd0p1). */
        int pc = part_scan_disk(d);
        if (pc <= 0) { klog_add("BOOT", "bootselect: no partition table"); continue; }
        for (int p = 0; p < pc; p++) {
            part_ent_t *pe = part_get_disk(d, p);
            /* CatOS volumes start at LBA 1 (right after the MBR), so the
             * sanity check must allow 1 -- `< 2` rejected every volume. */
            if (!pe || !pe->valid || pe->start_lba < 1) {
                klog_add("BOOT", "bootselect: bad partition entry");
                continue;
            }
            if (block_select_disk(d) != 0) {
                klog_add("BOOT", "bootselect: disk select failed");
                continue;
            }
            if (fat_mount_at(pe->start_lba) != 0) {
                klog_add("BOOT", "bootselect: volume mount failed");
                continue;
            }

            int ver = 0;
            if (!volume_version(&ver)) {
                klog_add("BOOT", "bootselect: volume without /bin/sh.ce");
                continue;
            }
            klog_add("BOOT", "bootselect: found an installed volume");
            if (ver > best_ver) {
                best_ver = ver;
                best_disk = d;
                best_part = p;
                best_lba = pe->start_lba;
            }
        }
    }

    /* Restore the disk AND the volume the caller had mounted: probing walks
     * every partition, so the FAT layer would otherwise be left pointing at
     * whichever one happened to be scanned last. */
    if (best_disk < 0) klog_add("BOOT", "bootselect: nothing installed");
    if (saved >= 0) block_select_disk(saved);
    if (saved_part >= 1) fat_mount_at(saved_part);
    if (best_disk < 0) return 0;

    out->installed = 1;
    out->disk = best_disk;
    out->partition = best_part;
    out->part_lba = best_lba;
    out->version = best_ver;
    return 1;
}
