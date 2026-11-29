#ifndef BOOTORIGIN_H
#define BOOTORIGIN_H

/* How this kernel got here.
 *
 * The hard-disk path uses our own stage1/stage2 (which reports boot_device
 * 0x80 in the multiboot block it builds), while the ISO path is GRUB with
 * boot_device 0xE0+.  The splash and `about` show this so "did I boot from
 * the disk or from the CD?" is never a guess.
 */
const char *boot_origin(void);

#endif
