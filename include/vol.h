#ifndef VOL_H
#define VOL_H

#include <stdint.h>

/*
 * CatOS volume tag - the "system resource disk" marker.
 *
 * A formatted disk carries a 24-byte tag in the unused tail of its MBR
 * boot code (offset 0x1A0..0x1B7, i.e. between the bootstrap code and the
 * disk signature at 0x1B8).  fat_mkfs() zeroes that area, so the tag is
 * written *after* formatting and survives re-formatting only when the user
 * asks for it.  GRUB's MBR would never fit in the first 0x1A0 bytes, so a
 * tagged disk is a CatOS data/system disk, not a multi-boot disk.
 *
 * At boot kernel_main() scans every disk for the tag and makes that disk
 * the active one, so the whole system (/, /bin apps, user files) lives on
 * the resource disk instead of on whatever disk happens to be first.
 *
 *   offset  size  field
 *   0x1A0   8     magic "CATOSRSC"
 *   0x1A8   1     version (1)
 *   0x1A9   1     flags (bit0 = system resource disk)
 *   0x1AA   1     label length
 *   0x1AB   1     reserved
 *   0x1AC   4     volume start LBA (1 for a fat_mkfs volume)
 *   0x1B0   8     label, space padded ("CATOS-SYS")
 */

#define VOL_LABEL_MAX 9

/* 0 = the disk carries a CatOS tag; label (may be NULL) receives it. */
int  vol_tag_read(int disk, char *label, int cap);
/* Write/replace the tag of `disk`.  `label` may be NULL for "CATOS-SYS".
 * Returns 0 on success (including a read-back check). */
int  vol_tag_write(int disk, const char *label);
int  vol_tag_clear(int disk);
/* Disk index carrying the system-resource tag, or -1. */
int  vol_find_resource(void);
/* Short description for `disk`/`usb`/the installer: "resource disk",
 * "tagged", or "" when untagged. */
const char *vol_tag_desc(int disk);

#endif
