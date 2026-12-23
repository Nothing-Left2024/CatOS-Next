/* block.c - unified block device layer.
 *
 * Every detected mass-storage device is one entry in a small table, so a
 * machine can mix controller types (SATA + a USB stick, ATA + RAM disk):
 *
 *   hd0  ahci port 0        hd3  usb mass storage #0
 *   hd1  ahci port 1        hd4  ram disk (live mode)
 *
 * Backends:
 *   ahci   every implemented SATA port with an attached disk
 *   ata    legacy PIO ATA, when no AHCI disk answered
 *   usb    USB mass storage (registered by usb.c via block_add_disk)
 *   ram    RAM disk, created by the boot code when no disk exists at all
 *
 * Upper layers (partition parser, FAT) use the *active* disk through the
 * argument-less block_read/write.  block_read_disk()/block_write_disk()
 * exist for the partition scanner, which has to peek at every drive's MBR
 * without disturbing the mounted volume.
 */
#include "block.h"
#include "io.h"
#include "ata.h"
#include "ahci.h"
#include "usb.h"
#include "mm.h"
#include <stdint.h>

enum { BK_OTHER = 0, BK_AHCI, BK_ATA, BK_RAM, BK_USB };

typedef struct {
    uint8_t  kind;
    uint8_t  hw;            /* backend-private index (AHCI port / USB dev) */
    uint32_t sectors;
    char     kind_name[8];  /* "ahci" / "ata" / "usb" / "ram" (extensible) */
} bdev_t;

static bdev_t  bdevs[BLOCK_MAX_DISKS];
static int     nbdevs;
static int     cur_disk;
static int     use_ram;
static uint32_t ata_sectors;

/* ---- RAM disk -------------------------------------------------------- */
/* 4 KiB pages hold 8 sectors each; a sector -> page indirection means the
 * disk does not have to be physically contiguous (pfa_alloc0 returns single
 * frames).  The boot code sizes it to whatever fits. */
#define RAMDISK_MAX_PAGES 4096u                  /* 16 MiB ceiling */
static uint32_t *ram_pages[RAMDISK_MAX_PAGES];
static uint32_t  ram_npages;
static uint32_t  ram_sectors;

static int ram_xfer(uint32_t lba, uint8_t count, void *buf, int write) {
    uint8_t *p = (uint8_t *)buf;
    while (count--) {
        if (lba >= ram_sectors) return -1;
        uint32_t *page = ram_pages[lba >> 3];
        if (!page) return -1;
        uint8_t *dst = (uint8_t *)page + (lba & 7u) * 512u;
        if (write) {
            for (int i = 0; i < 512; i++) dst[i] = p[i];
        } else {
            for (int i = 0; i < 512; i++) p[i] = dst[i];
        }
        p += 512;
        lba++;
    }
    return 0;
}

/* ---- table helpers --------------------------------------------------- */
static int kind_of(const char *s) {
    if (!s) return BK_OTHER;
    if (s[0] == 'a' && s[1] == 'h') return BK_AHCI;
    if (s[0] == 'a' && s[1] == 't') return BK_ATA;
    if (s[0] == 'u') return BK_USB;
    if (s[0] == 'r') return BK_RAM;
    return BK_OTHER;
}

static void kind_text(int kind, char *out, int cap) {
    const char *s = kind == BK_AHCI ? "ahci" : kind == BK_ATA ? "ata"
                  : kind == BK_USB ? "usb" : kind == BK_RAM ? "ram" : "none";
    int i = 0;
    while (*s && i < cap - 1) out[i++] = *s++;
    out[i] = 0;
}

static int add_disk(int kind, const char *kind_name, int hw, uint32_t sectors) {
    if (nbdevs >= BLOCK_MAX_DISKS || sectors == 0) return -1;
    bdev_t *b = &bdevs[nbdevs];
    b->kind = (uint8_t)kind;
    b->hw = (uint8_t)hw;
    b->sectors = sectors;
    kind_text(kind, b->kind_name, sizeof(b->kind_name));
    if (kind_name && kind_name[0]) {
        int i = 0;
        while (kind_name[i] && i < (int)sizeof(b->kind_name) - 1) {
            b->kind_name[i] = kind_name[i]; i++;
        }
        b->kind_name[i] = 0;
    }
    return nbdevs++;
}

int block_add_disk(const char *kind, int hw, uint32_t sectors) {
    if (!kind) kind = "usb";
    return add_disk(kind_of(kind), kind, hw, sectors);
}

int block_disk_hw(int index) {
    if (index < 0 || index >= nbdevs) return -1;
    return bdevs[index].hw;
}

/* ---- init / backend dispatch ---------------------------------------- */
void block_init(void) {
    nbdevs = 0;
    cur_disk = 0;
    use_ram = 0;
    ata_sectors = 0;

    if (ahci_init() == 0) {
        int n = ahci_port_count();
        for (int i = 0; i < n; i++)
            add_disk(BK_AHCI, "ahci", i, ahci_port_sectors(i));
    }
    if (nbdevs == 0) {
        /* No usable SATA disk: try the legacy PIO path as well, so a
         * SATA/IDE disk the firmware left in IDE-compatible mode is still
         * found (and an old PATA machine keeps working). */
        int na = ata_scan();
        for (int i = 0; i < na; i++)
            add_disk(BK_ATA, "ata", i, ata_dev_sectors(i));
    }
    /* Keep the COM1 boot trace informative about which backend won. */
    {
        const char *s = "[blk] ";
        while (*s) {
            for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
            outb(0x3F8, (uint8_t)*s++);
        }
        const char *k = block_backend();
        while (*k) {
            for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
            outb(0x3F8, (uint8_t)*k++);
        }
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, '\n');
    }
}

int block_ahci(void) {
    for (int i = 0; i < nbdevs; i++) if (bdevs[i].kind == BK_AHCI) return 1;
    return 0;
}

const char *block_backend(void) {
    if (cur_disk < 0 || cur_disk >= nbdevs) return use_ram ? "ram" : "none";
    return bdevs[cur_disk].kind_name;
}

const char *block_disk_kind(int index) {
    if (index < 0 || index >= nbdevs) return "none";
    return bdevs[index].kind_name;
}

int block_read_disk(int disk, uint32_t lba, uint8_t count, void *buf) {
    if (disk < 0 || disk >= nbdevs) return -1;
    switch (bdevs[disk].kind) {
    case BK_AHCI:
        if (ahci_select_port(bdevs[disk].hw) != 0) return -1;
        return ahci_read_sectors(lba, count, buf);
    case BK_ATA:
        if (ata_use(bdevs[disk].hw) != 0) return -1;
        return ata_read_sectors(lba, count, buf);
    case BK_RAM:
        return ram_xfer(lba, count, buf, 0);
    case BK_USB:
        return usb_msc_read(bdevs[disk].hw, lba, count, buf);
    default:
        return -1;
    }
}

int block_write_disk(int disk, uint32_t lba, uint8_t count, const void *buf) {
    if (disk < 0 || disk >= nbdevs) return -1;
    switch (bdevs[disk].kind) {
    case BK_AHCI:
        if (ahci_select_port(bdevs[disk].hw) != 0) return -1;
        return ahci_write_sectors(lba, count, buf);
    case BK_ATA:
        if (ata_use(bdevs[disk].hw) != 0) return -1;
        return ata_write_sectors(lba, count, buf);
    case BK_RAM:
        return ram_xfer(lba, count, (void *)buf, 1);
    case BK_USB:
        return usb_msc_write(bdevs[disk].hw, lba, count, buf);
    default:
        return -1;
    }
}

int block_read(uint32_t lba, uint8_t count, void *buf) {
    return block_read_disk(cur_disk, lba, count, buf);
}
int block_write(uint32_t lba, uint8_t count, const void *buf) {
    return block_write_disk(cur_disk, lba, count, buf);
}
uint32_t block_total_sectors(void) {
    if (cur_disk < 0 || cur_disk >= nbdevs) return 0;
    return bdevs[cur_disk].sectors;
}

int block_is_blank_disk(void) {
    uint8_t sec[512];
    if (block_disk_count() <= 0) return 0;
    if (block_read(0, 1, sec) != 0) return 0;
    if (sec[510] == 0x55 && sec[511] == 0xAA) return 0;   /* has a boot record */
    return 1;                                             /* never partitioned */
}

/* ---- multiple disks ------------------------------------------------- */
int block_disk_count(void) { return nbdevs; }

int block_select_disk(int index) {
    if (index < 0 || index >= nbdevs) return -1;
    if (bdevs[index].kind == BK_AHCI && ahci_select_port(bdevs[index].hw) != 0)
        return -1;
    if (bdevs[index].kind == BK_ATA && ata_use(bdevs[index].hw) != 0)
        return -1;
    cur_disk = index;
    return 0;
}

int block_cur_disk(void) { return cur_disk; }

uint32_t block_disk_sectors(int index) {
    if (index < 0 || index >= nbdevs) return 0;
    return bdevs[index].sectors;
}

void block_disk_name(int index, char *buf, int cap) {
    if (!buf || cap <= 0) return;
    int n = 0;
    buf[n++] = 'h';
    if (n < cap - 1) buf[n++] = 'd';
    uint32_t v = (uint32_t)(index < 0 ? 0 : index);
    char tmp[8]; int k = 0;
    if (!v) tmp[k++] = '0';
    while (v) { tmp[k++] = (char)('0' + v % 10); v /= 10; }
    while (k > 0 && n < cap - 1) buf[n++] = tmp[--k];
    buf[n] = 0;
}

int block_find_disk(const char *name) {
    if (!name || !*name) return -1;
    /* bare number */
    if (name[0] >= '0' && name[0] <= '9') {
        int v = 0, i = 0;
        while (name[i] >= '0' && name[i] <= '9') { v = v * 10 + (name[i] - '0'); i++; }
        if (!name[i] && v >= 0 && v < nbdevs) return v;
        return -1;
    }
    /* "hdN" */
    if (name[0] == 'h' && name[1] == 'd') {
        int v = 0, i = 2;
        if (!name[i]) return -1;
        while (name[i] >= '0' && name[i] <= '9') { v = v * 10 + (name[i] - '0'); i++; }
        if (!name[i] && v >= 0 && v < nbdevs) return v;
        return -1;
    }
    /* "<kind><hw>" such as usb0 / ahci1 / ata0 / ram0 */
    for (int d = 0; d < nbdevs; d++) {
        const char *k = bdevs[d].kind_name;
        int i = 0;
        while (k[i] && name[i] == k[i]) i++;
        if (i == 0 || (k[i] && !name[i])) continue;
        int v = 0, j = i;
        while (name[j] >= '0' && name[j] <= '9') { v = v * 10 + (name[j] - '0'); j++; }
        if (name[j]) continue;
        if (v == bdevs[d].hw) return d;
    }
    return -1;
}

int block_rescan(void) {
    if (use_ram) return nbdevs;

    /* Remember the active disk by identity, then rebuild the AHCI part of
     * the table (USB/RAM entries stay where they are). */
    int cur_kind = (cur_disk >= 0 && cur_disk < nbdevs) ? bdevs[cur_disk].kind : -1;
    int cur_hw   = (cur_disk >= 0 && cur_disk < nbdevs) ? bdevs[cur_disk].hw : -1;

    int n = ahci_rescan();
    if (n <= 0) {
        /* no controller at all: only the existing non-AHCI disks remain */
        int w = 0;
        for (int i = 0; i < nbdevs; i++)
            if (bdevs[i].kind != BK_AHCI) bdevs[w++] = bdevs[i];
        nbdevs = w;
    } else {
        int w = 0;
        bdev_t tmp[BLOCK_MAX_DISKS];
        for (int i = 0; i < n && w < BLOCK_MAX_DISKS; i++) {
            if (ahci_port_sectors(i) == 0) continue;
            tmp[w].kind = BK_AHCI;
            tmp[w].hw = (uint8_t)i;
            tmp[w].sectors = ahci_port_sectors(i);
            kind_text(BK_AHCI, tmp[w].kind_name, sizeof(tmp[w].kind_name));
            w++;
        }
        for (int i = 0; i < nbdevs && w < BLOCK_MAX_DISKS; i++)
            if (bdevs[i].kind != BK_AHCI) tmp[w++] = bdevs[i];
        for (int i = 0; i < w; i++) bdevs[i] = tmp[i];
        nbdevs = w;
    }

    cur_disk = nbdevs > 0 ? 0 : -1;
    for (int i = 0; i < nbdevs; i++)
        if (bdevs[i].kind == cur_kind && bdevs[i].hw == cur_hw) { cur_disk = i; break; }
    if (cur_disk >= 0) block_select_disk(cur_disk);
    return nbdevs;
}

/* ---- RAM disk -------------------------------------------------------- */
int block_ramdisk_create(uint32_t sectors) {
    /* A CD-ROM live boot builds the RAM disk even when hard disks are
     * attached: the live root must be the RAM disk, not an installed disk. */
    if (use_ram || nbdevs >= BLOCK_MAX_DISKS) return -1;
    uint32_t pages = (sectors + 7u) / 8u;
    if (!pages) return -1;
    if (pages > RAMDISK_MAX_PAGES) pages = RAMDISK_MAX_PAGES;
    uint32_t i;
    for (i = 0; i < pages; i++) {
        void *f = pfa_alloc0();
        if (!f) break;
        ram_pages[i] = (uint32_t *)f;
    }
    if (i < pages) {                            /* not enough RAM: roll back */
        for (uint32_t k = 0; k < i; k++) { pfa_free(ram_pages[k]); ram_pages[k] = 0; }
        if (i == 0) return -1;
        pages = i;
    }
    ram_npages = pages;
    ram_sectors = pages * 8u;
    use_ram = 1;
    cur_disk = add_disk(BK_RAM, "ram", 0, ram_sectors);
    return cur_disk < 0 ? -1 : 0;
}

int block_is_ramdisk(void) {
    /* True only while the RAM disk is the ACTIVE disk.  A CD live session
     * can have real disks in the table too; after `cd /dev/hd0` the root is
     * a real disk again and sysmode/live checks must not call it a ramdisk. */
    return use_ram && cur_disk >= 0 && cur_disk < nbdevs &&
           bdevs[cur_disk].kind == BK_RAM;
}
uint32_t block_ramdisk_bytes(void) { return ram_sectors ? ram_sectors * 512u : 0; }
