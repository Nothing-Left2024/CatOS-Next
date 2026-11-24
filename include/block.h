#ifndef BLOCK_H
#define BLOCK_H

#include <stdint.h>

#define BLOCK_SECTOR_SIZE 512
#define BLOCK_MAX_DISKS   8

/* Block device abstraction.  Every detected mass-storage device becomes one
 * numbered disk, no matter which controller it sits behind:
 *
 *   hd0..hdN   AHCI/SATA ports, legacy PIO ATA, USB mass storage
 *              (Bulk-Only Transport), or the live-mode RAM disk
 *
 * The table is built once at boot by block_init() (AHCI or ATA) and then
 * extended by usb_init() for each USB drive it enumerates.  Upper layers
 * (partition parser, FAT) always use the *active* disk, selected with
 * block_select_disk(); block_read_disk()/block_write_disk() address a
 * specific disk without changing that selection (the partition scanner
 * needs this to look at every drive's MBR).
 *
 * Disk 0 is the boot disk unless the CatOS resource-disk tag (see vol.h)
 * names another one; kernel_main() selects that one before mounting.
 */
void     block_init(void);
int      block_ahci(void);                       /* 1 if any AHCI disk exists */
const char *block_backend(void);                 /* kind of the active disk */

int      block_read(uint32_t lba, uint8_t count, void *buf);
int      block_write(uint32_t lba, uint8_t count, const void *buf);
uint32_t block_total_sectors(void);

/* ---- multiple disks ------------------------------------------------- */
int      block_disk_count(void);                 /* number of detected disks */
int      block_select_disk(int index);           /* 0 = ok; sets active disk */
int      block_cur_disk(void);                   /* active disk index */
uint32_t block_disk_sectors(int index);          /* sectors of a given disk */
/* name like "hd0" / "hd1"; at most `cap` bytes */
void     block_disk_name(int index, char *buf, int cap);
/* backend as text: "ahci" / "ata" / "usb" / "ram" / "none" */
const char *block_disk_kind(int index);
/* "hd2" / "ahci1" / "usb0" / "ata0" / "ram0" / "2" -> disk index or -1 */
int      block_find_disk(const char *name);
/* add a disk discovered by another driver (USB).  `kind` is stored as text
 * ("usb"); `hw` is the driver-private device number.  Returns the new disk
 * index, or -1 when the table is full. */
int      block_add_disk(const char *kind, int hw, uint32_t sectors);
int      block_disk_hw(int index);               /* driver-private number */
int      block_rescan(void);                     /* re-probe SATA hot-plug */

/* read/write a *specific* disk (does not change the active selection) */
int      block_read_disk(int disk, uint32_t lba, uint8_t count, void *buf);
int      block_write_disk(int disk, uint32_t lba, uint8_t count, const void *buf);

/* ---- RAM disk (live mode) ------------------------------------------- */
/* Create a RAM-backed block device of ~`sectors` sectors (rounded to 4 KiB
 * pages, at most 16 MiB) when no real disk was found.  Returns 0 on
 * success; the caller then runs fat_mkfs() over it. */
int      block_ramdisk_create(uint32_t sectors);
int      block_is_ramdisk(void);
uint32_t block_ramdisk_bytes(void);

/* 1 when the active disk has no boot record at LBA0 (no 0x55AA signature),
 * i.e. it was never partitioned or formatted.  The shell uses this to turn
 * a brand-new SATA disk into a usable FAT32 volume at first boot instead of
 * leaving the user at a prompt where every file command fails. */
int      block_is_blank_disk(void);

#endif
