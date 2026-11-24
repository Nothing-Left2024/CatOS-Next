/* atapi.c - ATAPI CD-ROM reader (secondary IDE channel, master).
 *
 * The ATA PIO driver in ata.c deliberately owns the hard disk (it probes
 * all four slots and binds to the first IDENTIFY DEVICE that answers, so
 * an ATAPI device is skipped).  This file talks to the CD separately:
 * IDENTIFY PACKET DEVICE to detect it, then the PACKET command (0xA0)
 * with a 12-byte SCSI READ(10) per transfer.
 */

#include "atapi.h"
#include "io.h"

#define BASE 0x170
#define CTRL 0x376
#define DEV  0xA0                 /* master, LBA mode */

#define ST_BSY 0x80
#define ST_DRDY 0x40
#define ST_DRQ 0x08
#define ST_ERR 0x01

#define WAIT_MAX 4000000u

static int present;

/* serial diagnostics (COM1) */
static void dbg(const char *s) {
    while (*s) {
        while (!(inb(0x3F8 + 5) & 0x20)) { }
        outb(0x3F8, (uint8_t)*s++);
    }
}
static void dbg_hex8(uint8_t v) {
    static const char *h = "0123456789abcdef";
    char b[5]; b[0] = '0'; b[1] = 'x';
    b[2] = h[(v >> 4) & 0xF]; b[3] = h[v & 0xF]; b[4] = 0;
    dbg(b);
}

static int wait_idle(void) {
    for (uint32_t t = 0; t < WAIT_MAX; t++)
        if (!(inb(BASE + 7) & ST_BSY)) return 0;
    return -1;
}

static int wait_drq(void) {
    for (uint32_t t = 0; t < WAIT_MAX; t++) {
        uint8_t st = inb(BASE + 7);
        if (st & ST_ERR) return -1;
        if (st & ST_BSY) continue;
        if (st & ST_DRQ) return 0;
    }
    return -1;
}

static void select_dev(void) {
    outb(BASE + 6, DEV);
    for (int i = 0; i < 4; i++) inb(CTRL);   /* 400 ns settle */
}

int atapi_init(void) {
    present = 0;
    if (wait_idle() != 0) { dbg("[atapi] busy\n"); return -1; }
    select_dev();

    outb(BASE + 2, 0);
    outb(BASE + 3, 0);
    outb(BASE + 4, 0);
    outb(BASE + 5, 0);
    if (wait_idle() != 0) { dbg("[atapi] busy2\n"); return -1; }
    outb(BASE + 7, 0xA1);                    /* IDENTIFY PACKET DEVICE */

    if (wait_drq() != 0) {
        dbg("[atapi] no DRQ st="); dbg_hex8(inb(BASE + 7));
        dbg(" mid="); dbg_hex8(inb(BASE + 4));
        dbg(" low="); dbg_hex8(inb(BASE + 3));
        dbg("\n");
        return -1;
    }
    /* QEMU does not keep the 0x14/0xEB signature in LBA mid/low after
     * IDENTIFY PACKET, so the reliable test is "the device answered with
     * DRQ".  A plain ATA disk aborts 0xA1 and sets ERR, which wait_drq()
     * turns into -1.  Drain the 256-word identification block either way. */
    uint16_t sig[256];
    for (int i = 0; i < 256; i++) sig[i] = inw(BASE);
    (void)sig;
    present = 1;
    dbg("[atapi] CD-ROM ready\n");
    return 0;
}

int atapi_ready(void) { return present; }

int atapi_read(uint32_t lba, uint32_t count, void *buf) {
    if (!present || count == 0) return -1;
    if (count > 16) count = 16;              /* 32 KiB per command */

    if (wait_idle() != 0) return -1;
    select_dev();

    outb(BASE + 1, 0);                       /* features */
    outb(BASE + 2, 0);                       /* sector count: 0 = PACKET */
    outb(BASE + 3, 0);                       /* LBA low */
    outb(BASE + 4, 0x08);                    /* byte count limit 0x0800 = 2048 */
    outb(BASE + 5, 0x00);
    outb(BASE + 7, 0xA0);                    /* PACKET */

    if (wait_drq() != 0) return -1;

    uint8_t cmd[12];
    cmd[0]  = 0x28;                          /* READ(10) */
    cmd[1]  = 0;
    cmd[2]  = (uint8_t)(lba >> 24);
    cmd[3]  = (uint8_t)(lba >> 16);
    cmd[4]  = (uint8_t)(lba >> 8);
    cmd[5]  = (uint8_t)(lba);
    cmd[6]  = 0;
    cmd[7]  = (uint8_t)(count >> 8);
    cmd[8]  = (uint8_t)(count);
    cmd[9]  = 0;
    cmd[10] = 0;
    cmd[11] = 0;
    for (int i = 0; i < 6; i++)
        outw(BASE, (uint16_t)(cmd[i * 2] | (cmd[i * 2 + 1] << 8)));

    uint8_t *p = (uint8_t *)buf;
    for (uint32_t s = 0; s < count; s++) {
        if (wait_drq() != 0) return -1;
        uint16_t *w = (uint16_t *)(p + s * ATAPI_SECTOR_SIZE);
        for (int i = 0; i < ATAPI_SECTOR_SIZE / 2; i++) w[i] = inw(BASE);
    }
    return 0;
}
