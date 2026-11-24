#ifndef PART_H
#define PART_H

#include <stdint.h>

#define PART_MAX 16            /* 4 primary + up to 12 logical */

typedef struct {
    uint8_t  type;             /* MBR partition type (0x0B/0x0C = FAT32 LBA) */
    uint8_t  boot;             /* 0x80 = active */
    uint32_t start_lba;        /* absolute LBA of partition start */
    uint32_t sectors;          /* number of sectors */
    int      valid;            /* 1 if this slot describes a real partition */
} part_ent_t;

/* Probe the partition table of the *active* block device and fill the list.
 * Handles MBR/EBR and GPT (via the protective MBR).  Returns the number of
 * partitions found, 0 on no table / error. */
int part_init(void);

/* Same for one specific disk, without changing the active selection.
 * Every disk keeps its own table, which is what /dev/hd0p1 .. /dev/hd3p2
 * and the installer's disk list are built from. */
int part_scan_disk(int disk);
int part_scanned(int disk);

/* 1 when the active disk uses GPT (protective MBR seen on the last probe). */
int part_is_gpt(void);
int part_is_gpt_disk(int disk);

/* Accessors for the active disk (compatibility with the single-disk code). */
int            part_count(void);
part_ent_t    *part_get(int i);
/* Name of a partition device, e.g. "hd0p1" (index 0 -> hd0p1). */
const char    *part_dev_name(int i);
/* Same for an explicit disk. */
int            part_count_disk(int disk);
part_ent_t    *part_get_disk(int disk, int i);
const char    *part_dev_name_disk(int disk, int i);
/* Index of the partition starting at `lba` on `disk`, or -1. */
int            part_index_of_lba(int disk, uint32_t lba);

/* Find a partition by /dev leaf name; returns index or -1.  Accepts
 * "hd1p2", "ahci0p1", "usb0p1" and the legacy "hda2" (current disk). */
int part_by_name(const char *name);
/* Locate a leaf name: fills the disk index and its start LBA.  0 = found. */
int part_locate(const char *name, int *disk, uint32_t *start_lba);

/* The primary FAT32 partition of the active disk used for mounting (first
 * 0x0B/0x0C slot).  Returns its start LBA, or 0 if none. */
uint32_t part_fat_start_lba(void);

#endif
