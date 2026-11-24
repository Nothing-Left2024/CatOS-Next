#ifndef HWINFO_H
#define HWINFO_H

/* Print a hardware summary: CPU, RAM, display, storage (SATA/AHCI ports,
 * partitions), PCI bus, network, firmware.  Used by the `hwinfo` shell
 * command (alias `hw`). */
void hw_print(void);

/* One-line CPU brand string ("Intel(R) Xeon(R) CPU E3-1230 V2"), or "" */
const char *hw_cpu_brand(void);

/* One-line storage summary for the boot screen:
 *   "ahci 8086:2922, 1 ctrl, 1 disk"  /  "ram 16 MiB (live)"  /  "none" */
const char *hw_storage_summary(void);

#endif
