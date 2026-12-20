#ifndef BOOTSRC_H
#define BOOTSRC_H

/* Which medium did the kernel actually boot from?
 *
 * The medium decides the system root:
 *   - disk boot: that physical disk (the one whose BIOS drive number the
 *     stage1/stage2 bootloader reports in the multiboot boot_device field)
 *     is the root volume; its /bin, /etc/autostart, /etc/startmenu,
 *     /etc/profile (PATH) and desktop setup are the ones used.
 *   - CD-ROM boot: the RAM disk built by the kernel is the root volume, so
 *     the live CD never silently uses an installed hard disk's /bin.
 */
#define BOOT_MEDIUM_UNKNOWN 0
#define BOOT_MEDIUM_DISK    1
#define BOOT_MEDIUM_CD      2

int  boot_medium(void);          /* BOOT_MEDIUM_* (detected once) */
int  boot_bios_drive(void);      /* 0x80.., or -1 if multiboot omits it */
int  boot_disk_index(void);      /* block-layer disk index for disk boot */
const char *boot_medium_name(void);

#endif
