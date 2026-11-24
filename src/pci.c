/* pci.c - shared PCI configuration-space helpers.
 * Extracted from net.c so AHCI/storage can enumerate the same way. */
#include "pci.h"
#include "io.h"

uint32_t pci_cfg_read(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off) {
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)(dev & 0x1F) << 11) | ((uint32_t)(fn & 7) << 8) |
                    (uint32_t)(off & 0xFC);
    outl(0xCF8, addr);
    return inl(0xCFC);
}

void pci_cfg_write(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t v) {
    uint32_t addr = 0x80000000u | ((uint32_t)bus << 16) |
                    ((uint32_t)(dev & 0x1F) << 11) | ((uint32_t)(fn & 7) << 8) |
                    (uint32_t)(off & 0xFC);
    outl(0xCF8, addr);
    outl(0xCFC, v);
}

int pci_find_class_nth(int nth, uint8_t cls, uint8_t subclass, uint8_t prog_if,
                       uint8_t *bus, uint8_t *dev, uint8_t *fn) {
    /* Include buses 0..7: QEMU's q35 puts AHCI behind a bridge on another bus. */
    int seen = 0;
    for (uint16_t b = 0; b < 8; b++)
        for (uint8_t d = 0; d < 32; d++)
            for (uint8_t f = 0; f < 8; f++) {
                uint32_t id = pci_cfg_read((uint8_t)b, d, f, 0);
                if ((uint16_t)(id & 0xFFFFu) == PCI_VENDOR_INVALID) continue;
                /* config 0x08 = revision | progIF<<8 | subclass<<16 | class<<24;
                 * after >>8 the three bytes are progIF, subclass, class.  The
                 * old code read them as class, subclass, progIF, which only
                 * worked because AHCI happens to have class==progIF==1 and
                 * made every UHCI/EHCI lookup miss. */
                uint32_t cc = pci_cfg_read((uint8_t)b, d, f, 0x08) >> 8;
                uint8_t pi = (uint8_t)(cc & 0xFF);
                uint8_t sc = (uint8_t)((cc >> 8) & 0xFF);
                uint8_t c  = (uint8_t)((cc >> 16) & 0xFF);
                if (c != cls) continue;
                if (subclass != 0xFF && sc != subclass) continue;
                if (prog_if != 0xFF && pi != prog_if) continue;
                if (seen++ != nth) continue;
                if (bus)  *bus  = (uint8_t)b;
                if (dev)  *dev  = d;
                if (fn)   *fn   = f;
                return 1;
            }
    return 0;
}

int pci_find_class(uint8_t cls, uint8_t subclass, uint8_t prog_if,
                   uint8_t *bus, uint8_t *dev, uint8_t *fn) {
    return pci_find_class_nth(0, cls, subclass, prog_if, bus, dev, fn);
}

uint32_t pci_bar(uint8_t bus, uint8_t dev, uint8_t fn, int idx) {
    if (idx < 0 || idx > 5) return 0;
    uint32_t bar = pci_cfg_read(bus, dev, fn, 0x10 + 4 * idx);
    if (!bar || bar == 0xFFFFFFFFu) return 0;
    if (bar & 1u) return bar & 0xFFFFFFFEu;    /* I/O BAR */
    return bar & 0xFFFFFFF0u;                  /* 32-bit memory BAR */
}

uint32_t pci_bar0(uint8_t bus, uint8_t dev, uint8_t fn) {
    return pci_bar(bus, dev, fn, 0);
}
