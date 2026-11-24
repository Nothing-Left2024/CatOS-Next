#ifndef AHCI_H
#define AHCI_H

#include <stdint.h>

#define AHCI_SECTOR_SIZE 512
#define AHCI_MAX_PORTS   8      /* implemented ports per controller */
#define AHCI_MAX_CTRL    4      /* AHCI controllers probed per machine */

/* Probe every AHCI controller (PCI class 01:06, any prog-if) and bring up
 * every implemented port that has a direct-attached ATA disk.  Returns 0
 * when at least one port is usable, -1 otherwise; the caller then falls
 * back to legacy PIO ATA (and finally to the RAM disk in live mode). */
int  ahci_init(void);

/* Is any AHCI port ready for block I/O? */
int  ahci_ready(void);

/* Enumerated ports (only ports that answered IDENTIFY count). */
int      ahci_port_count(void);
int      ahci_port_ready(int port);
uint32_t ahci_port_sectors(int port);
uint32_t ahci_port_sig(int port);
int      ahci_port_dev(int port);       /* ATA device: 0 master / 1 slave */
int      ahci_port_ctrl(int port);      /* controller index of this port */
int      ahci_port_phys(int port);      /* physical port number on it */
/* IDENTIFY model string ("Samsung SSD 860", "QEMU HARDDISK", ...) */
const char *ahci_port_model(int port);

/* Controllers found by ahci_init(). */
int        ahci_ctrl_count(void);
uint16_t   ahci_ctrl_vendor(int i);
uint16_t   ahci_ctrl_device(int i);
uint32_t   ahci_ctrl_pi(int i);         /* implemented-ports bitmask */
const char *ahci_ctrl_info(int i);      /* "8086:2922 pi=003f" */

/* Select the port the read/write calls below act on.  0 = ok. */
int      ahci_select_port(int port);
int      ahci_cur_port(void);

/* Re-check link status on every implemented port and start any disk that
 * appeared since boot (a tiny, polling form of hot-plug).  Returns count. */
int      ahci_rescan(void);

/* Read/write `count` sectors at LBA on the selected port.  0 = ok, -1 err.
 * buf must be physical (identity-mapped) with room for count*512 bytes. */
int  ahci_read_sectors(uint32_t lba, uint8_t count, void *buf);
int  ahci_write_sectors(uint32_t lba, uint8_t count, const void *buf);

/* Total sectors of the currently selected port. */
uint32_t ahci_total_sectors(void);

/* Debug: "ahci 8086:2922, 1 ctrl, 1 disk". */
const char *ahci_info(void);

#endif
