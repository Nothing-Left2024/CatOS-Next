#ifndef FAT_H
#define FAT_H

#include <stdint.h>

/*
 * CatOS FAT32 on-disk layer over the ATA driver.
 *
 * The volume geometry is NOT hard-coded: the drive size comes from ATA
 * IDENTIFY and fat_mkfs() picks sectors/cluster (SPC) and the FAT size
 * from the actual capacity.  The whole FAT #1 is cached in RAM.
 *
 * Volume layout (partition starts at LBA 1, right after the MBR):
 *   LBA 0          MBR (one 0x0C partition)
 *   LBA 1          FAT32 DBR (BPB)
 *   LBA 2          FSInfo
 *   LBA 3..31      reserved (DBR backup at LBA 7)
 *   LBA 33..       FAT #1 (FATSz32 sectors)
 *   ...            FAT #2
 *   ...            data area, cluster 2 = root directory
 *
 * Only 8.3 short names are supported (stored upper-case); LFN entries
 * are skipped when reading.
 */

#define FAT_CLUSTER_SZ_MAX (64u * 512u)        /* 32 KiB, max with SPC=64 */
#define FAT_CACHE_MAX      (4u * 1024 * 1024)  /* FAT #1 cache cap */

#define FAT_EOC        0x0FFFFFFF
#define FAT_ATTR_DIR   0x10
#define FAT_ATTR_FILE  0x20

typedef struct {
    uint8_t  name[11];      /* 8.3 padded with spaces */
    uint8_t  attr;
    uint32_t cluster;       /* first cluster */
    uint32_t size;
    uint8_t  name83[11];    /* 8.3 name of the entry that was resolved */
    char     disp[64];      /* display name: LFN when the entry has one,
                             * otherwise the rendered 8.3 name */
} fat_dirent_t;

/* probe the drive; returns 0 if a FAT32 volume is ready, -1 otherwise.
 * On success caches the FAT table and geometry. */
int  fat_probe(void);

/* Mount the FAT32 volume whose boot sector starts at absolute LBA `part`.
 * Used by fat_probe() and by the shell's `mount N` command, which switches
 * between the MBR partitions that part.c exposes as /dev/hdaN. */
int  fat_mount_at(uint32_t part);

/* Human-readable reason for the last failed fat_probe()/fat_mount_at():
 * "NTFS volume (only FAT32 is supported)", "FAT16 volume (...)",
 * "no boot record (blank volume?)", ...  Always non-NULL. */
const char *fat_last_error(void);
/* Override it (fs.c keeps the most specific reason when several mount
 * attempts fail in a row). */
void        fat_set_error(const char *msg);

/* Where the currently mounted volume starts (absolute LBA). */
uint32_t fat_part_start(void);
uint32_t fat_volume_clusters(void);
/* Build a fresh FAT32 volume (size from the block layer) plus the standard
 * top-level directories.  Returns 0 on success, or -1 with the reason in
 * fat_last_error() -- every write is verified, so a read-only / failing disk
 * is reported instead of silently producing an unmountable volume. */
int  fat_mkfs(void);

/* 1 when fat_last_error() holds a real message (used so callers never store
 * the "unknown error" placeholder back into the error slot). */
int  fat_has_error(void);
void fat_clear_error(void);

uint32_t fat_root(void);                    /* root directory cluster */
uint32_t fat_cluster_size(void);            /* bytes per cluster */
uint32_t fat_disk_sectors(void);            /* total sectors on the drive */

/* convert a user name ("note", "a.txt") to an 8.3 padded 11-byte name */
void fat_name83(const char *name, uint8_t out[11]);
/* render an 8.3 name back to a human string (lower-case) */
void fat_name_show(const uint8_t *n83, char *out);

/* directory ops */
typedef int (*fat_iter_cb)(const char *name, const uint8_t *n83, uint8_t attr,
                           uint32_t clus, uint32_t size, void *ud);
/* walk a directory; cb returns non-zero to stop.  `name` is the long name
 * when the entry has one, otherwise the 8.3 name rendered lower-case. */
int  fat_iterate(uint32_t dirclus, fat_iter_cb cb, void *ud);

int  fat_lookup(uint32_t dirclus, const uint8_t *name83, fat_dirent_t *out);
/* lookup by display name (long name or 8.3, case-insensitive) */
int  fat_lookup_name(uint32_t dirclus, const char *name, fat_dirent_t *out);
/* create a file/dir by display name; keeps the name as an LFN when needed */
int  fat_create(uint32_t parent, const char *name, uint8_t attr);
/* delete an entry (and its LFN run); frees the file chain, not directories */
int  fat_unlink(uint32_t dirclus, const char *name);
/* remove the entry only, leaving its cluster chain allocated (rename) */
int  fat_unlink_keep(uint32_t dirclus, const char *name);
int  fat_dir_is_empty(uint32_t clus);
uint32_t fat_total_clusters(void);
uint32_t fat_free_clusters(void);
/* stream-copy a file into dst_parent under a new name */
int  fat_copy(uint32_t src_clus, uint32_t size, uint32_t dst_parent, const char *dst_name);

int  fat_mkdir(uint32_t parent, const uint8_t *name83);   /* 0 ok */
int  fat_mkfile(uint32_t parent, const uint8_t *name83, uint32_t size);  /* 0 ok */
/* update size (and cluster) of an existing entry in dir */
int  fat_update_entry(uint32_t dirclus, const uint8_t *name83,
                      uint32_t cluster, uint32_t size);

/* file data */
int  fat_read_file(uint32_t clus, uint32_t size, char *out);
/* rewrite a file: reuses cluster chain, extends with new clusters as needed */
int  fat_write_file(uint32_t clus, const char *data, uint32_t size);
void fat_free_chain(uint32_t clus);
void fat_sync(void);                        /* flush the cached FAT */

/* cluster / FAT access (also used for directory walking) */
uint32_t fat_get(uint32_t clus);
uint32_t fat_alloc(void);
/* Free one FAT slot in the cached table (fsck repair).  The caller must
 * fat_sync() to push it to disk. */
void     fat_release(uint32_t clus);
/* Test hook (Phase 5d): journal a FAT sector that marks one free cluster
 * as EOC, WITHOUT committing the transaction.  Returns the cluster used,
 * or -1.  A reboot from here must roll the sector back. */
int      fat_debug_journal_bump(void);
int  fat_read_cluster(uint32_t clus, uint8_t *out);
int  fat_write_cluster(uint32_t clus, const uint8_t *buf);

#endif
