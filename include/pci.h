#ifndef PCI_H
#define PCI_H

#include <stdint.h>

/* PCI configuration space access (mechanism #1, CF8/CFC).  Shared by the
 * network driver, AHCI and anything else that needs to enumerate devices. */
uint32_t pci_cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off);
void     pci_cfg_write(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v);

/* Find a device by class code (e.g. 0x010601 for AHCI).  Fills bus/dev/fn
 * and returns 1 on the first match, 0 if none.  `subclass` and `prog_if`
 * of 0xFF mean "don't care". */
int pci_find_class(uint8_t cls, uint8_t subclass, uint8_t prog_if,
                   uint8_t *bus, uint8_t *dev, uint8_t *fn);

/* Same, but returns the Nth match (0-based).  Callers that must see every
 * controller of a class (e.g. two SATA controllers on one board) loop with
 * nth = 0, 1, 2, ... until 0 is returned. */
int pci_find_class_nth(int nth, uint8_t cls, uint8_t subclass, uint8_t prog_if,
                       uint8_t *bus, uint8_t *dev, uint8_t *fn);

/* Read the BAR0 value / size and map it.  Returns the 32-bit base address
 * (masked to the memory/IO region), or 0 on failure.  For memory BARs the
 * caller must have paging set up if the address is high; our identity map
 * covers the low 512 MiB. */
uint32_t pci_bar0(uint8_t bus, uint8_t dev, uint8_t fn);
/* BAR index 0..5 (config offsets 0x10 + 4*idx).  AHCI uses BAR5. */
uint32_t pci_bar(uint8_t bus, uint8_t dev, uint8_t fn, int idx);

#define PCI_VENDOR_INVALID 0xFFFFu

#define PCI_CLASS_STORAGE      0x01u
#define PCI_SUBCLASS_SATA      0x06u
#define PCI_PROGIF_AHCI        0x01u

#define PCI_COMMAND            0x04u
#define PCI_COMMAND_IO         0x0001u
#define PCI_COMMAND_MEM        0x0002u
#define PCI_COMMAND_MASTER     0x0004u

#endif
