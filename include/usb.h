#ifndef USB_H
#define USB_H

#include <stdint.h>

/*
 * CatOS USB support - UHCI host controller + USB mass storage class.
 *
 * Scope: the UHCI (USB 1.1) companion controller that every QEMU i440fx,
 * VMware and VirtualBox machine exposes, USB 2.0 devices run at full speed.
 * EHCI/xHCI are NOT driven yet; `usb` reports them as "unsupported" so a
 * machine whose only controller is EHCI says so instead of silently
 * showing no drives.
 *
 * Each mass-storage LUN becomes a block device ("hdN") through
 * block_add_disk(), so `format`, `ls`, `cd /dev/hdN` and the installer work
 * on a USB stick exactly like on a SATA disk.
 *
 * Transport: Bulk-Only (BBB) with SCSI transparent commands
 * (INQUIRY, TEST UNIT READY, READ CAPACITY(10), READ(10), WRITE(10)).
 */

#define USB_MAX_MSC 4

int  usb_init(void);                  /* probe controllers, enumerate drives */
int  usb_present(void);               /* 1 when a UHCI controller was found */
int  usb_ctrl_count(void);
const char *usb_ctrl_info(int i);     /* "UHCI 00:1f.2 2 ports" */
int  usb_port_count(void);

int  usb_msc_count(void);
const char *usb_msc_name(int i);      /* "vendor product", static buffer */
uint32_t usb_msc_sectors(int i);
int  usb_msc_read(int i, uint32_t lba, uint8_t count, void *buf);
int  usb_msc_write(int i, uint32_t lba, uint8_t count, const void *buf);

int  usb_rescan(void);                /* re-enumerate ports; returns msc count */
const char *usb_log(void);            /* last enumeration steps, for `usb` */
const char *usb_last_error(void);

#endif
