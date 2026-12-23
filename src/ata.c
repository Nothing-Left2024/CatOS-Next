#include "ata.h"
#include "io.h"

/* PIO ATA driver with channel/device discovery.
 *
 * ata_identify() probes four IDE slots (primary/secondary bus x
 * master/slave) and remembers the first one that answers IDENTIFY
 * DEVICE with a non-zero capacity; all later reads/writes go to that
 * slot.  This makes the same kernel work under QEMU, VMware, Bochs
 * and real hardware without any configuration.
 *
 * ATA command protocol (important under VMware, which holds BSY for a
 * little longer after a sector write than QEMU does):
 *   - before selecting a device or issuing a command, wait for BSY to
 *     clear;
 *   - after the data phase, wait for BSY to clear before the next command;
 *     writing the command register while BSY=1 is rejected by the drive;
 *     QEMU returns ready instantly so the old code worked there, VMware
 *     did not;
 *   - DRQ/ERR are checked only after a command has been issued, inside
 *     the data-ready wait (DRQ may remain latched between commands and
 *     must not block a fresh command);
 *   - no FLUSH CACHE (0xE7) command is sent: these virtual disks commit
 *     each PIO sector synchronously, and the old code wrote 0xE7 while
 *     BSY was still set; VMware rejected it and the controller stuck busy,
 *     which surfaced as "WR upd FAIL" while installing built-in apps.
 */

#define CMD_READ       0x20
#define CMD_WRITE      0x30
#define CMD_IDENTIFY   0xEC

#define STAT_BSY   0x80
#define STAT_DRDY  0x40
#define STAT_DFQ   0x20
#define STAT_DRQ   0x08
#define STAT_ERR   0x01

/* A real IDE drive answers IDENTIFY within a few hundred status polls; the
 * old 4,000,000 made floating/empty slots burn ~5.7 s under QEMU and over a
 * minute under VMware (each inb is a VM-exit there), which looks like a boot
 * hang at 62%.  1,000,000 is still far above worst-case real-device latency
 * while floating buses are skipped instantly by the 0xFF check below. */
#define WAIT_MAX    1000000u

/* selected slot (filled by ata_identify) */
static uint16_t g_base = 0x1F0;   /* data register */
static uint16_t g_ctrl = 0x3F6;   /* alt status / device control */
static uint8_t  g_dev  = 0xE0;    /* master, LBA mode (0xE0 master / 0xF0 slave) */

/* Wait until the drive is not busy.  BSY-only: DRQ/ERR are latched until
 * the next command and must not block selecting a new command.
 * Returns 0 when idle, -1 on timeout. */
static int wait_ready(void) {
    for (uint32_t t = 0; t < WAIT_MAX; t++) {
        if (!(inb(g_base + 7) & STAT_BSY)) return 0;
    }
    return -1;
}

/* Wait until DRQ=1 so a data transfer can start; -1 on error/timeout. */
static int wait_drq(void) {
    for (uint32_t t = 0; t < WAIT_MAX; t++) {
        uint8_t st = inb(g_base + 7);
        if (st & STAT_ERR) return -1;
        if (st & STAT_BSY) continue;
        if (st & STAT_DRQ) return 0;
    }
    return -1;
}

/* Local busy poll used by IDENTIFY before globals are bound to this slot. */
static int wait_ready_local(uint16_t base) {
    for (uint32_t t = 0; t < WAIT_MAX; t++) {
        if (!(inb(base + 7) & STAT_BSY)) return 0;
    }
    return -1;
}

/* Select the device and the high LBA28 nibble only after the drive is
 * idle; settle for a few I/O cycles afterwards (ATA requires ~400 ns). */
static void ata_select(uint32_t lba) {
    wait_ready();
    outb(g_base + 6, g_dev | ((lba >> 24) & 0x0F));
    for (int i = 0; i < 4; i++) io_wait();
}

/* Try IDENTIFY on one slot (slot is not selected in globals yet).
 * Returns 0 + *sectors on success. */
static int ata_try_identify(uint16_t base, uint16_t ctrl,
                            uint8_t dev, uint32_t *sectors) {
    /* Fast absent-device check: a floating IDE bus reads 0xFF (all status
     * bits set, an impossible combination for a real controller).  Do NOT
     * treat 0x00 as absent: VMware's virtual IDE controller reports 0x00
     * before a device is selected even when a disk is attached, which used
     * to make every disk invisible ("no disk detected"). */
    uint8_t st0 = inb(base + 7);
    if (st0 == 0xFFu) return -1;
    if (wait_ready_local(base) != 0) return -1;

    outb(base + 6, dev);                    /* select device (no LBA bit) */
    for (int i = 0; i < 4; i++) inb(ctrl);  /* 400ns settle */

    outb(base + 2, 0);                      /* sector count = 0 */
    outb(base + 3, 0);                      /* LBA low  = 0 */
    outb(base + 4, 0);                      /* LBA mid  = 0 */
    outb(base + 5, 0);                      /* LBA high = 0 */
    if (wait_ready_local(base) != 0) return -1;
    outb(base + 7, CMD_IDENTIFY);

    int got = 0;
    for (uint32_t t = 0; t < WAIT_MAX; t++) {
        uint8_t st = inb(base + 7);
        if (st & STAT_BSY) continue;        /* busy */
        if (st & STAT_ERR) break;           /* error: no device here */
        if (st & STAT_DRQ) { got = 1; break; }  /* DRQ: data ready */
    }
    if (!got) return -1;

    uint16_t id[256];
    for (int i = 0; i < 256; i++) id[i] = inw(base);

    /* POST-IDENTIFY: read status so the controller leaves the
     * command-complete state; the next command may be rejected otherwise. */
    (void)inb(base + 7);

    uint32_t lba28 = (uint32_t)id[60] | ((uint32_t)id[61] << 16);
    if (lba28 == 0) {                                /* fall back to LBA48 */
        uint64_t lba48 = (uint64_t)id[100]
                       | ((uint64_t)id[101] << 16)
                       | ((uint64_t)id[102] << 32)
                       | ((uint64_t)id[103] << 48);
        lba28 = (lba48 > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)lba48;
    }
    if (lba28 == 0) return -1;
    if (sectors) *sectors = lba28;
    return 0;
}

/* ---- multi-device table ---------------------------------------------- */

#define ATA_MAX_DEV 4

typedef struct {
    uint16_t base, ctrl;
    uint8_t  lba_dev;
    uint32_t sectors;
} ata_dev_t;

static ata_dev_t ata_devs[ATA_MAX_DEV];
static int ata_ndev;
static int ata_cur = -1;

int ata_dev_count(void) { return ata_ndev; }

uint32_t ata_dev_sectors(int i) {
    return (i >= 0 && i < ata_ndev) ? ata_devs[i].sectors : 0;
}

int ata_current(void) { return ata_cur; }

int ata_use(int i) {
    if (i < 0 || i >= ata_ndev) return -1;
    ata_cur = i;
    g_base = ata_devs[i].base;
    g_ctrl = ata_devs[i].ctrl;
    g_dev  = ata_devs[i].lba_dev;
    return 0;
}

/* Probe all four slots and register every drive that answers. */
int ata_scan(void) {
    static const struct slot { uint16_t base, ctrl; uint8_t identify_dev, lba_dev; } slots[4] = {
        { 0x1F0, 0x3F6, 0xA0, 0xE0 },   /* primary   master */
        { 0x1F0, 0x3F6, 0xB0, 0xF0 },   /* primary   slave  */
        { 0x170, 0x376, 0xA0, 0xE0 },   /* secondary master */
        { 0x170, 0x376, 0xB0, 0xF0 },   /* secondary slave  */
    };
    ata_ndev = 0;
    for (int i = 0; i < 4 && ata_ndev < ATA_MAX_DEV; i++) {
        uint32_t sec = 0;
        if (ata_try_identify(slots[i].base, slots[i].ctrl,
                             slots[i].identify_dev, &sec) == 0 && sec > 0) {
            ata_dev_t *d = &ata_devs[ata_ndev];
            d->base = slots[i].base;
            d->ctrl = slots[i].ctrl;
            d->lba_dev = slots[i].lba_dev;
            d->sectors = sec;
            ata_ndev++;
        }
    }
    if (ata_ndev > 0) ata_use(0);
    return ata_ndev;
}

/* Probe all four IDE slots; remember the first working one. */
int ata_identify(uint32_t *sectors) {
    /* identify_dev selects without LBA bit (0xA0/0xB0, traditional for
     * IDENTIFY); lba_dev is what subsequent reads/writes must use. */
    static const struct slot { uint16_t base, ctrl; uint8_t identify_dev, lba_dev; } slots[4] = {
        { 0x1F0, 0x3F6, 0xA0, 0xE0 },   /* primary   master */
        { 0x1F0, 0x3F6, 0xB0, 0xF0 },   /* primary   slave  */
        { 0x170, 0x376, 0xA0, 0xE0 },   /* secondary master */
        { 0x170, 0x376, 0xB0, 0xF0 },   /* secondary slave  */
    };
    (void)slots;
    if (ata_ndev == 0) ata_scan();
    if (ata_ndev == 0) return -1;
    ata_use(0);
    if (sectors) *sectors = ata_devs[0].sectors;
    return 0;
}

static int ata_read_sectors_raw(uint32_t lba, uint8_t count, uint8_t *p);
static int ata_write_sectors_raw(uint32_t lba, uint8_t count, const uint8_t *p);

int ata_read_sectors(uint32_t lba, uint8_t count, void *buf) {
    uint8_t *p = (uint8_t *)buf;
    if (count == 0) return -1;
    for (int attempt = 0; attempt < 4; attempt++) {
        wait_ready();                       /* drain a possibly busy drive */
        if (ata_read_sectors_raw(lba, count, p) == 0) return 0;
    }
    return -1;
}

static int ata_read_sectors_raw(uint32_t lba, uint8_t count, uint8_t *p) {
    wait_ready();
    ata_select(lba);
    outb(g_base + 2, count);
    outb(g_base + 3, (uint8_t)lba);
    outb(g_base + 4, (uint8_t)(lba >> 8));
    outb(g_base + 5, (uint8_t)(lba >> 16));
    wait_ready();
    outb(g_base + 7, CMD_READ);

    for (int s = 0; s < count; s++) {
        if (wait_drq() != 0) return -1;
        uint16_t *w = (uint16_t *)(p + s * ATA_SECTOR_SIZE);
        for (int i = 0; i < 256; i++) w[i] = inw(g_base);
    }
    wait_ready();
    return 0;
}

int ata_write_sectors(uint32_t lba, uint8_t count, const void *buf) {
    const uint8_t *p = (const uint8_t *)buf;
    if (count == 0) return -1;
    for (int attempt = 0; attempt < 4; attempt++) {
        wait_ready();
        if (ata_write_sectors_raw(lba, count, p) == 0) return 0;
    }
    return -1;
}

static int ata_write_sectors_raw(uint32_t lba, uint8_t count, const uint8_t *p) {
    wait_ready();
    ata_select(lba);
    outb(g_base + 2, count);
    outb(g_base + 3, (uint8_t)lba);
    outb(g_base + 4, (uint8_t)(lba >> 8));
    outb(g_base + 5, (uint8_t)(lba >> 16));
    wait_ready();
    outb(g_base + 7, CMD_WRITE);

    for (int s = 0; s < count; s++) {
        if (wait_drq() != 0) return -1;
        const uint16_t *w = (const uint16_t *)(p + s * ATA_SECTOR_SIZE);
        for (int i = 0; i < 256; i++) outw(g_base, w[i]);
    }

    /* Wait for the drive to finish committing the sectors.  No FLUSH CACHE
     * command is issued: these virtual disks (QEMU IDE, VMware IDE) commit
     * each PIO sector synchronously, and writing 0xE7 while the drive still
     * holds BSY/DRQ was rejected and left the controller stuck busy under
     * VMware (and left QEMU's drive spinning on BSY after the command). */
    wait_ready();
    if (inb(g_base + 7) & STAT_ERR) return -1;
    return 0;
}
