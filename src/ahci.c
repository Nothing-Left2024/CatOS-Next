/* ahci.c - AHCI (SATA) driver: every controller, every implemented port.
 *
 *  - PCI class 01:06 detection with *any* prog-if (0 = IDE-emulation, 1 =
 *    AHCI, 0x80 = legacy).  A controller that exposes a valid ABAR/CAP/VS
 *    is driven as AHCI even when the firmware left it in IDE mode.
 *  - up to AHCI_MAX_CTRL controllers (chipset SATA + an add-in card) with
 *    up to AHCI_MAX_PORTS ports each; all disks are pooled into one list
 *  - COMRESET (PxSCTL DET 1 -> 0) before the first command when the link
 *    is not already up, so a cold disk spins up instead of being missed
 *  - per-port command list / FIS / PRDT tables (identity-mapped heap)
 *  - READ/WRITE DMA EXT with full 48-bit LBA
 *  - IDENTIFY DEVICE per port for capacity, signature and model string
 *  - port soft-reset on command error, one automatic retry
 *  - ahci_rescan() for polling-style hot-plug of attached disks
 *
 * No interrupts: commands are polled on PxCI / PxTFD.  On total failure
 * ahci_init() returns -1 and the block layer falls back to legacy PIO ATA.
 */
#include "ahci.h"
#include "pci.h"
#include "mm.h"
#include "io.h"
#include "paging.h"
#include <stdint.h>

/* ---- AHCI register offsets (AHCI 1.3.1 section 3.2) ---- */
#define AHCI_CAP          0x00u        /* host capabilities (read-only) */
#define AHCI_GHC          0x04u        /* global host control */
#define AHCI_IS           0x08u        /* interrupt status */
#define AHCI_PI           0x0Cu        /* ports implemented */
#define AHCI_VS           0x10u        /* version */
#define GHCAE             (1u << 0)     /* AHCI enable */
#define GHCRST            (1u << 1)     /* controller reset */

#define PORT_REGS         0x100u
#define PORT_STRIDE       0x80u
#define PxCLB             0x00u
#define PxCLBU            0x04u
#define PxFB              0x08u
#define PxFBU             0x0Cu
#define PxIS              0x10u
#define PxIE              0x14u
#define PxCMD             0x18u
#define PxTFD             0x20u
#define PxSIG             0x24u
#define PxSSTS            0x28u
#define PxSCTL            0x2Cu
#define PxSERR            0x30u
#define PxCI              0x38u
#define PxSACT            0x3Cu

#define CMD_ST            (1u << 0)     /* start command list processing */
#define CMD_FRE           (1u << 4)     /* FIS receive enable */
#define CMD_FR            (1u << 14)    /* FIS receive running (read-only) */
#define CMD_CR            (1u << 15)    /* command list running (read-only) */

#define SSTS_DET_MASK     0x0Fu
#define SSTS_DET_NONE     0x00u         /* no device detected */
#define SSTS_DET_PRESENT  0x03u         /* device present, link up */

/* PxTFD mirrors the ATA status register: bit 0 ERR, bit 3 DRQ, bit 5 DF
 * (device fault), bit 6 BSY, bit 7 DRDY.  The old TFD_BUSY was (1 << 7),
 * i.e. DRDY -- "device ready" -- so every finished command looked busy.  On
 * QEMU the status usually reads 0x50 (DRDY|DSC) and the bug stayed hidden;
 * VMware reports 0xC0 (BSY|DRDY) for a moment after the FIS lands, so the
 * whole disk came up read-only: "cannot read sector 0", "format: write
 * failed". */
#define TFD_ERR           (1u << 0)
#define TFD_DF            (1u << 5)
#define TFD_BSY           (1u << 6)
#define TFD_DRDY          (1u << 7)
#define TFD_DRQ           (1u << 3)

#define FIS_H2D          0x27u
#define FIS_COMMAND_UPDATE (1u << 7)
#define CMD_READ_DMA_EXT  0x25u
#define CMD_WRITE_DMA_EXT 0x35u
#define CMD_IDENTIFY      0xECu

#define ATA_DEV_LBA48     (0x40u)       /* LBA bit, device 0, for 48-bit cmds */
#define ATA_DEV_LBA28     (0xE0u)       /* LBA mode, device 0 */

#define SIG_ATA           0x00000101u
#define SIG_ATAPI         0x0000EB14u
#define SIG_PM            0x0000C33Cu   /* port multiplier */

/* ---- command header (32 bytes) / PRD (16 bytes) ---- */
typedef struct {
    uint16_t opts;          /* CFL = FIS length in dwords, bit6 = write */
    uint16_t prdtl;
    uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv[3];
} __attribute__((packed)) ahci_cmd_hdr_t;

typedef struct {
    uint32_t base;
    uint32_t base_hi;
    uint32_t res;
    uint32_t bytes;         /* byte count minus one */
} __attribute__((packed)) ahci_prd_t;

#define CT_FIS_OFF  0x00u
#define CT_PRD_OFF  0x80u
#define CT_SIZE     0x200u

#define CMD_SLOTS  4
#define CMD_HDR_W  (1u << 6)    /* DW0 bit 6: write direction */

/* ---- controller table ---- */
typedef struct {
    volatile uint32_t *abar;
    uint32_t pi;                /* ports implemented */
    uint16_t vendor, device;
    uint8_t  bus, dev, fn, progif;
} ahci_ctrl_t;

/* Per-port state.  `ports[]` is indexed by controller slot; only ports the
 * controller reports as implemented get a slot. */
typedef struct {
    uint8_t  ctrl;          /* index into ctrls[] */
    uint8_t  phys;          /* physical port number on that controller */
    volatile uint32_t *regs;
    uint8_t  *cmd_list;
    uint8_t  *fis_buf;
    uint8_t  *cmd_tab;
    ahci_cmd_hdr_t *hdr;
    uint32_t sectors;       /* LBA48/LBA28 capacity from IDENTIFY */
    uint32_t sig;           /* PxSIG */
    char     model[41];     /* IDENTIFY words 27..46, trimmed */
    int      started;       /* port_start() succeeded */
    int      usable;        /* started + IDENTIFY answered */
    uint8_t  errs;          /* consecutive failed commands (fail fast) */
} ahci_port_t;

static ahci_ctrl_t ctrls[AHCI_MAX_CTRL];
static int nctrl;
static ahci_port_t ports[AHCI_MAX_CTRL * AHCI_MAX_PORTS];
static int nslots;                      /* slots in ports[] that were probed */
static int enum_ports[AHCI_MAX_CTRL * AHCI_MAX_PORTS];  /* slot order */
static int nports;                      /* usable disks (enumerated) */
static int cur_enum = -1;               /* currently selected enumerated slot */
static int ahci_ok;

/* align a heap pointer up to `a` (power of two) */
static uint8_t *align_ptr(void *p, uint32_t a) {
    uint32_t v = (uint32_t)p;
    return (uint8_t *)((v + a - 1) & ~(a - 1));
}

static uint32_t mmio_read(volatile uint32_t *r) { return *r; }
static void mmio_write(volatile uint32_t *r, uint32_t v) { *r = v; }

/* COM1 diagnostics: boot-time probing has no other output channel yet. */
static void a_com1(const char *s) {
    while (*s) {
        for (int i = 0; i < 100000; i++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*s++);
    }
}
static void a_num(uint32_t v) {
    char b[11]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    while (n) { char c = b[--n]; for (int i = 0; i < 100000; i++) if (inb(0x3F8 + 5) & 0x20) break; outb(0x3F8, (uint8_t)c); }
}
static void a_hex(uint32_t v) {
    const char *h = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) {
        char c = h[(v >> i) & 0xF];
        for (int k = 0; k < 100000; k++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)c);
    }
}

#define PR(p, off)   mmio_read(&(p)->regs[(off) / 4])
#define PW(p, off,v) mmio_write(&(p)->regs[(off) / 4], (v))

static void delay_us(uint32_t n) {
    volatile uint32_t k;
    while (n--) { k = 0; while (k < 40) k++; }
}
static int wait_clr(ahci_port_t *p, uint32_t off, uint32_t mask, uint32_t tries) {
    while (tries-- && (PR(p, off) & mask)) delay_us(10);
    return (PR(p, off) & mask) ? 0 : 1;
}
static int wait_set(ahci_port_t *p, uint32_t off, uint32_t mask, uint32_t tries) {
    while (tries-- && !(PR(p, off) & mask)) delay_us(10);
    return (PR(p, off) & mask) ? 1 : 0;
}

/* ---- small string helpers (no libc) ---- */
static void s_copy(char *d, const char *s, int cap) {
    int i = 0;
    if (cap <= 0) return;
    while (s && s[i] && i < cap - 1) { d[i] = s[i]; i++; }
    d[i] = 0;
}
static void s_dec(char *d, int *n, int cap, uint32_t v) {
    char b[11]; int k = 0;
    if (!v) b[k++] = '0';
    while (v) { b[k++] = (char)('0' + v % 10); v /= 10; }
    while (k > 0 && *n < cap - 1) d[(*n)++] = b[--k];
    d[*n] = 0;
}
static void s_hex4(char *d, int *n, int cap, uint32_t v) {
    const char *h = "0123456789abcdef";
    for (int i = 12; i >= 0; i -= 4)
        if (*n < cap - 1) d[(*n)++] = h[(v >> i) & 0xF];
    d[*n] = 0;
}

int ahci_ready(void) { return ahci_ok; }
int ahci_port_count(void) { return nports; }
int ahci_cur_port(void) { return cur_enum; }
int ahci_ctrl_count(void) { return nctrl; }

uint16_t ahci_ctrl_vendor(int i) {
    return (i >= 0 && i < nctrl) ? ctrls[i].vendor : 0;
}
uint16_t ahci_ctrl_device(int i) {
    return (i >= 0 && i < nctrl) ? ctrls[i].device : 0;
}
uint32_t ahci_ctrl_pi(int i) {
    return (i >= 0 && i < nctrl) ? ctrls[i].pi : 0;
}

const char *ahci_ctrl_info(int i) {
    static char buf[40];
    int n = 0;
    if (i < 0 || i >= nctrl) return "";
    s_hex4(buf, &n, (int)sizeof(buf), ctrls[i].vendor);
    if (n < (int)sizeof(buf) - 1) buf[n++] = ':';
    s_hex4(buf, &n, (int)sizeof(buf), ctrls[i].device);
    s_copy(buf + n, " pi=", (int)sizeof(buf) - n);
    n += 4;
    s_hex4(buf, &n, (int)sizeof(buf), ctrls[i].pi);
    buf[n] = 0;
    return buf;
}

const char *ahci_info(void) {
    static char buf[72];
    int n = 0;
    s_copy(buf, "ahci ", (int)sizeof(buf)); n = 5;
    if (nctrl > 0) {
        s_hex4(buf, &n, (int)sizeof(buf), ctrls[0].vendor);
        if (n < (int)sizeof(buf) - 1) buf[n++] = ':';
        s_hex4(buf, &n, (int)sizeof(buf), ctrls[0].device);
    } else {
        s_copy(buf + n, "none", (int)sizeof(buf) - n); n += 4;
    }
    s_copy(buf + n, ", ", (int)sizeof(buf) - n); n += 2;
    s_dec(buf, &n, (int)sizeof(buf), (uint32_t)nctrl);
    s_copy(buf + n, " ctrl, ", (int)sizeof(buf) - n); n += 7;
    s_dec(buf, &n, (int)sizeof(buf), (uint32_t)nports);
    s_copy(buf + n, " disk", (int)sizeof(buf) - n); n += 5;
    buf[n] = 0;
    return buf;
}

static int phys_of(int idx) {
    if (idx < 0 || idx >= nports) return -1;
    return enum_ports[idx];
}

int ahci_port_ready(int idx) {
    int p = phys_of(idx);
    return (p >= 0 && ports[p].usable) ? 1 : 0;
}
uint32_t ahci_port_sectors(int idx) {
    int p = phys_of(idx);
    return (p >= 0) ? ports[p].sectors : 0;
}
uint32_t ahci_port_sig(int idx) {
    int p = phys_of(idx);
    return (p >= 0) ? ports[p].sig : 0;
}
int ahci_port_dev(int idx) {
    int p = phys_of(idx);
    return (p >= 0) ? 0 : 0;            /* SATA: always device 0 */
}
int ahci_port_ctrl(int idx) {
    int p = phys_of(idx);
    return (p >= 0) ? (int)ports[p].ctrl : -1;
}
int ahci_port_phys(int idx) {
    int p = phys_of(idx);
    return (p >= 0) ? (int)ports[p].phys : -1;
}
const char *ahci_port_model(int idx) {
    int p = phys_of(idx);
    return (p >= 0) ? ports[p].model : "";
}

/* ---- per-port DMA table allocation (done once, on first start) ---- */
static int port_alloc_tables(ahci_port_t *p) {
    if (p->cmd_list) return 1;
    void *raw1 = kmalloc(256 + 1024);
    void *raw2 = kmalloc(256 + 256);
    void *raw3 = kmalloc(CMD_SLOTS * CT_SIZE + 256);
    if (!raw1 || !raw2 || !raw3) return 0;
    p->cmd_list = align_ptr(raw1, 1024);
    p->fis_buf  = align_ptr(raw2, 256);
    p->cmd_tab  = align_ptr(raw3, 256);
    p->hdr = (ahci_cmd_hdr_t *)p->cmd_list;
    for (int i = 0; i < CMD_SLOTS; i++) {
        p->hdr[i].opts = 0; p->hdr[i].prdtl = 0; p->hdr[i].prdbc = 0;
        p->hdr[i].ctba = 0; p->hdr[i].ctbau = 0;
        p->hdr[i].rsv[0] = p->hdr[i].rsv[1] = p->hdr[i].rsv[2] = 0;
    }
    for (int i = 0; i < CMD_SLOTS * (int)CT_SIZE; i++) p->cmd_tab[i] = 0;
    return 1;
}

static int port_stop(ahci_port_t *p) {
    /* AHCI 1.3.1 section 10.1.1, the order matters:
     *   1. clear PxCMD.ST and wait for PxCMD.CR to drop (command engine off)
     *   2. clear PxCMD.FRE and wait for PxCMD.FR to drop (FIS engine off)
     * Only then may PxCLB / PxFB be reprogrammed.  The old version cleared
     * ST only, so port_start() rewrote PxFB while the FIS engine was still
     * running.  QEMU ignores that; VMware logs
     *   "AHCI-VMM: PxFB being modified while PxCMD.FR is set"
     * and from then on the port never completes a command again -- every
     * read/write times out with PxTFD=0xC0 (BSY|DRDY), which is exactly the
     * "cannot read sector 0" / "format: write failed" report on VMware. */
    PW(p, PxCMD, PR(p, PxCMD) & ~CMD_ST);
    if (!wait_clr(p, PxCMD, CMD_CR, 500)) return 0;
    PW(p, PxCMD, PR(p, PxCMD) & ~CMD_FRE);
    return wait_clr(p, PxCMD, CMD_FR, 500);
}

static int port_start(ahci_port_t *p) {
    if (!port_alloc_tables(p)) return 0;
    /* Stop port and wait for command/FIS engine to quiesce */
    if (!port_stop(p)) { a_com1("[ahci] cr-stuck p"); a_num((uint32_t)p->phys); a_com1("\n"); return 0; }

    PW(p, PxCLB,  (uint32_t)(uintptr_t)p->cmd_list);
    PW(p, PxCLBU, 0);
    PW(p, PxFB,   (uint32_t)(uintptr_t)p->fis_buf);
    PW(p, PxFBU,  0);

    PW(p, PxIE,   0);                  /* polled I/O: no interrupts */
    PW(p, PxIS,   0xFFFFFFFFu);
    PW(p, PxSERR, 0xFFFFFFFFu);
    PW(p, PxCMD, PR(p, PxCMD) | CMD_FRE);
    if (!wait_set(p, PxCMD, CMD_FR, 500)) return 0;
    PW(p, PxCMD, PR(p, PxCMD) | CMD_ST);
    if (!wait_set(p, PxCMD, CMD_CR, 500)) return 0;
    p->started = 1;
    return 1;
}

/* Drive the SATA link through a COMRESET.  Needed on real hardware (and on
 * a cold VMware disk) where the firmware left the port in an unknown state;
 * emulators usually come up with DET=3 already, so this is a no-op there. */
static void port_comreset(ahci_port_t *p) {
    if (PR(p, PxSSTS) == 0xFFFFFFFFu) return;      /* port not implemented */
    PW(p, PxSCTL, 0x301u);                         /* DET=1: COMRESET */
    delay_us(2000);
    PW(p, PxSCTL, 0x300u);                         /* DET=0: let it train */
    for (int i = 0; i < 200; i++) {                /* up to ~400 ms */
        if ((PR(p, PxSSTS) & SSTS_DET_MASK) == SSTS_DET_PRESENT) return;
        delay_us(1000);
    }
}

/* Trim the space-padded ATA model string out of IDENTIFY words 27..46. */
static void identify_model(const uint8_t *id, char *out, int cap) {
    int n = 0;
    for (int w = 0; w < 20 && n < cap - 1; w++) {
        uint8_t hi = id[54 + w * 2 + 1];        /* word high byte comes first */
        uint8_t lo = id[54 + w * 2];
        if (hi) out[n++] = (char)hi;
        if (lo && n < cap - 1) out[n++] = (char)lo;
    }
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == 0)) n--;
    out[n] = 0;
}

/* Wait for one command slot to finish: PxCI must drop, then the device has
 * to release BSY before PxTFD carries the final status.  VMware clears the
 * CI bit a moment before it writes the status FIS, so reading PxTFD once
 * right after CI clears catches BSY|DRDY (0xC0) and looks like a failure. */
static int cmd_wait(ahci_port_t *p, int slot, uint32_t timeout_us,
                    uint32_t *out_tfd) {
    uint32_t bit = 1u << slot;
    uint32_t wait = timeout_us;
    while (wait-- && (PR(p, PxCI) & bit)) delay_us(1);
    int done = !(PR(p, PxCI) & bit);
    uint32_t tfd = PR(p, PxTFD);
    for (int i = 0; i < 2000 && (tfd & TFD_BSY); i++) {
        delay_us(10);
        tfd = PR(p, PxTFD);
    }
    if (out_tfd) *out_tfd = tfd;
    return done && !(tfd & (TFD_ERR | TFD_DF));
}

/* IDENTIFY DEVICE on one port; fills p->sectors / p->model.  1 = success. */
static int port_identify(ahci_port_t *p) {
    uint8_t *id = (uint8_t *)kmalloc(512);
    if (!id) return 0;
    for (int i = 0; i < 512; i++) id[i] = 0;

    /* build a one-shot command directly on slot 0 of this port */
    ahci_cmd_hdr_t *h = &p->hdr[0];
    uint8_t *ct = p->cmd_tab;
    uint8_t *fis = ct + CT_FIS_OFF;
    ahci_prd_t *prd = (ahci_prd_t *)(ct + CT_PRD_OFF);
    h->opts = 5; h->prdtl = 1; h->prdbc = 0;
    h->ctba = (uint32_t)(uintptr_t)ct; h->ctbau = 0;
    for (int i = 0; i < 64; i++) fis[i] = 0;
    fis[0] = FIS_H2D; fis[1] = FIS_COMMAND_UPDATE; fis[2] = CMD_IDENTIFY;
    fis[4] = fis[5] = fis[6] = fis[7] = fis[8] = fis[9] = fis[10] = 0;
    fis[7] = 0xA0u;                       /* device 0, LBA off */
    fis[12] = 1; fis[13] = 0;
    prd[0].base = (uint32_t)(uintptr_t)id; prd[0].base_hi = 0;
    prd[0].res = 0; prd[0].bytes = 512u - 1u;

    PW(p, PxIS, 0xFFFFFFFFu);
    PW(p, PxSERR, 0xFFFFFFFFu);
    PW(p, PxCI, 1u);
    uint32_t tfd = 0;
    int ok = cmd_wait(p, 0, 2000000, &tfd);
    if (ok) {
        uint32_t lba28 = (uint32_t)id[120] | ((uint32_t)id[121] << 8) |
                         ((uint32_t)id[122] << 16) | ((uint32_t)id[123] << 24);
        uint32_t lo = (uint32_t)id[200] | ((uint32_t)id[201] << 8) |
                      ((uint32_t)id[202] << 16) | ((uint32_t)id[203] << 24);
        uint32_t hi = (uint32_t)id[204] | ((uint32_t)id[205] << 8) |
                      ((uint32_t)id[206] << 16) | ((uint32_t)id[207] << 24);
        p->sectors = hi ? 0xFFFFFFFFu : (lo ? lo : lba28);
        identify_model(id, p->model, (int)sizeof(p->model));
    }
    kfree(id);
    return ok;
}

/* Try to bring one probed port up as a data disk.  Returns 1 on success. */
static int port_bring_up(int slot) {
    ahci_port_t *p = &ports[slot];
    ahci_ctrl_t *c = &ctrls[p->ctrl];
    p->regs = &c->abar[PORT_REGS / 4 + (uint32_t)p->phys * (PORT_STRIDE / 4)];
    p->usable = 0;
    p->started = 0;
    p->model[0] = 0;
    p->errs = 0;                          /* 'disk rescan' clears a dead port */

    uint32_t det = PR(p, PxSSTS) & SSTS_DET_MASK;
    if (det != SSTS_DET_PRESENT) {
        port_comreset(p);                 /* cold disk / firmware left it down */
        det = PR(p, PxSSTS) & SSTS_DET_MASK;
    }
    if (det != SSTS_DET_PRESENT) {
        a_com1("[ahci] c"); a_num((uint32_t)p->ctrl);
        a_com1(" p"); a_num((uint32_t)p->phys);
        a_com1(" no link (det="); a_num(det); a_com1(")\n");
        return 0;
    }

    if (!port_start(p)) {
        a_com1("[ahci] c"); a_num((uint32_t)p->ctrl);
        a_com1(" p"); a_num((uint32_t)p->phys); a_com1(" start fail\n");
        return 0;
    }

    p->sig = PR(p, PxSIG);
    if ((p->sig & 0xFFFFu) == (SIG_ATAPI & 0xFFFFu)) {
        a_com1("[ahci] c"); a_num((uint32_t)p->ctrl);
        a_com1(" p"); a_num((uint32_t)p->phys); a_com1(" ATAPI (skipped)\n");
        return 0;                          /* optical device: not a block disk */
    }
    if ((p->sig & 0xFFFFu) == (SIG_PM & 0xFFFFu)) {
        a_com1("[ahci] c"); a_num((uint32_t)p->ctrl);
        a_com1(" p"); a_num((uint32_t)p->phys); a_com1(" port multiplier\n");
        return 0;
    }

    PW(p, PxSERR, 0xFFFFFFFFu);
    if (!port_identify(p)) {
        a_com1("[ahci] c"); a_num((uint32_t)p->ctrl);
        a_com1(" p"); a_num((uint32_t)p->phys); a_com1(" identify fail\n");
        return 0;
    }
    if (!p->sectors) p->sectors = 0xFFFFFFFFu;
    p->usable = 1;
    a_com1("[ahci] c"); a_num((uint32_t)p->ctrl);
    a_com1(" p"); a_num((uint32_t)p->phys);
    a_com1(": "); a_num(p->sectors); a_com1(" sectors \"");
    a_com1(p->model); a_com1("\"\n");
    return 1;
}

static void rebuild_enum(void) {
    nports = 0;
    for (int i = 0; i < nslots; i++)
        if (ports[i].usable) enum_ports[nports++] = i;
    if (cur_enum < 0 || cur_enum >= nports) cur_enum = nports ? 0 : -1;
}

int ahci_rescan(void) {
    if (!ahci_ok) return 0;
    for (int i = 0; i < nslots; i++) {
        ahci_port_t *p = &ports[i];
        if (p->usable) continue;
        port_bring_up(i);                 /* newly attached disk */
    }
    rebuild_enum();
    return nports;
}

/* Reset one controller and validate that it really is an AHCI engine. */
static int ctrl_bring_up(ahci_ctrl_t *c) {
    volatile uint32_t *abar = c->abar;
    uint32_t cmd = pci_cfg_read(c->bus, c->dev, c->fn, PCI_COMMAND);
    pci_cfg_write(c->bus, c->dev, c->fn, PCI_COMMAND,
                  cmd | PCI_COMMAND_MEM | PCI_COMMAND_MASTER);

    uint32_t cap0 = mmio_read(&abar[AHCI_CAP / 4]);
    uint32_t vs   = mmio_read(&abar[AHCI_VS / 4]);
    if (cap0 == 0xFFFFFFFFu || cap0 == 0 || vs == 0xFFFFFFFFu) {
        a_com1("[ahci] abar not AHCI (cap/vs junk)\n");
        return 0;
    }

    /* Reset controller (set AE first, then reset) */
    mmio_write(&abar[AHCI_GHC / 4], GHCAE);
    mmio_write(&abar[AHCI_GHC / 4], GHCAE | GHCRST);
    uint32_t tries = 500;
    while (tries-- && (mmio_read(&abar[AHCI_GHC / 4]) & GHCRST)) delay_us(10);
    if (mmio_read(&abar[AHCI_GHC / 4]) & GHCRST) {
        a_com1("[ahci] reset timeout\n");
        return 0;
    }
    mmio_write(&abar[AHCI_GHC / 4], GHCAE);

    c->pi = mmio_read(&abar[AHCI_PI / 4]) & ((1u << AHCI_MAX_PORTS) - 1u);
    a_com1("[ahci] "); a_hex(c->vendor); a_com1(":"); a_hex(c->device);
    a_com1(" progif="); a_num(c->progif);
    a_com1(" pi="); a_hex(c->pi); a_com1("\n");
    return 1;
}

int ahci_init(void) {
    nctrl = 0;
    nslots = 0;
    ahci_ok = 0;

    for (int nth = 0; nth < AHCI_MAX_CTRL; nth++) {
        uint8_t bus, dev, fn;
        /* subclass 0x06 = SATA; prog-if is NOT filtered: controllers in
         * IDE-emulation mode (0x00) still expose a working AHCI engine. */
        if (!pci_find_class_nth(nth, PCI_CLASS_STORAGE, PCI_SUBCLASS_SATA, 0xFF,
                                &bus, &dev, &fn))
            break;

        uint32_t id = pci_cfg_read(bus, dev, fn, 0);
        uint32_t cc = pci_cfg_read(bus, dev, fn, 0x08) >> 8;
        uint8_t progif = (uint8_t)((cc >> 16) & 0xFF);
        uint32_t bar5 = pci_bar(bus, dev, fn, 5);
        if (!bar5) {
            a_com1("[ahci] "); a_hex(id & 0xFFFFu); a_com1(":"); a_hex(id >> 16);
            a_com1(" no BAR5\n");
            continue;
        }
        if (paging_map_mmio(bar5 & 0xFFFFF000u, 0x2000) != 0) {
            a_com1("[ahci] mmio map fail\n");
            continue;
        }

        ahci_ctrl_t *c = &ctrls[nctrl];
        c->abar    = (volatile uint32_t *)(uintptr_t)bar5;
        c->vendor  = (uint16_t)(id & 0xFFFFu);
        c->device  = (uint16_t)(id >> 16);
        c->bus = bus; c->dev = dev; c->fn = fn; c->progif = progif;
        c->pi = 0;
        if (!ctrl_bring_up(c)) continue;
        nctrl++;
    }

    if (!nctrl) {
        a_com1("[ahci] no usable controller\n");
        return -1;
    }

    ahci_ok = 1;                          /* gates ahci_cmd / identify */
    for (int ci = 0; ci < nctrl; ci++)
        for (int p = 0; p < AHCI_MAX_PORTS; p++) {
            if (!(ctrls[ci].pi & (1u << p))) continue;
            ahci_port_t *pp = &ports[nslots];
            pp->ctrl = (uint8_t)ci;
            pp->phys = (uint8_t)p;
            pp->regs = 0;
            pp->cmd_list = 0;
            pp->usable = 0;
            pp->started = 0;
            nslots++;
            port_bring_up(nslots - 1);
        }

    rebuild_enum();
    if (!nports) { ahci_ok = 0; return -1; }
    return 0;
}

/* ---- block I/O on the selected port ---------------------------------- */
static int ahci_cmd(uint8_t ata_cmd, uint32_t lba, uint8_t count, void *buf, int write) {
    if (!ahci_ok || !buf || count == 0 || cur_enum < 0 || cur_enum >= nports) return -1;
    ahci_port_t *p = &ports[enum_ports[cur_enum]];
    /* A port that keeps timing out (dead disk, host-side I/O error such as a
     * full VM disk image) would otherwise stall every single read for seconds
     * -- 2 poll timeouts + 2 soft resets each.  Fail instantly once a few
     * commands in a row failed; 'disk rescan' brings the port back. */
    if (p->errs >= 4) return -1;

    uint32_t ci = PR(p, PxCI);
    int slot = -1;
    for (int i = 0; i < CMD_SLOTS; i++)
        if (!(ci & (1u << i))) { slot = i; break; }
    if (slot < 0) return -1;

    uint8_t *ct  = p->cmd_tab + (uint32_t)slot * CT_SIZE;
    uint8_t *fis = ct + CT_FIS_OFF;
    ahci_prd_t *prd = (ahci_prd_t *)(ct + CT_PRD_OFF);
    ahci_cmd_hdr_t *h = &p->hdr[slot];
    h->opts   = (uint16_t)(5u | (write ? CMD_HDR_W : 0u));
    h->prdtl  = 1;
    h->prdbc  = 0;
    h->ctba   = (uint32_t)(uintptr_t)ct;
    h->ctbau  = 0;

    /* H2D register FIS with a full 48-bit LBA (six bytes). */
    for (int i = 0; i < 64; i++) fis[i] = 0;
    fis[0] = FIS_H2D; fis[1] = FIS_COMMAND_UPDATE; fis[2] = ata_cmd;
    fis[4] = (uint8_t)(lba & 0xFF);
    fis[5] = (uint8_t)((lba >> 8) & 0xFF);
    fis[6] = (uint8_t)((lba >> 16) & 0xFF);
    fis[7] = ATA_DEV_LBA48;              /* LBA bit, device 0 */
    fis[8] = (uint8_t)((lba >> 24) & 0xFF);
    /* The block layer addresses sectors with a 32-bit LBA today, so bytes
     * 4-5 of the 48-bit LBA are always zero.  Written explicitly to avoid
     * shifting a 32-bit value by >= 32. */
    fis[9] = 0;
    fis[10]= 0;
    fis[12] = count & 0xFF;
    fis[13] = (uint8_t)((count >> 8) & 0xFF);

    prd[0].base    = (uint32_t)(uintptr_t)buf;
    prd[0].base_hi = 0;
    prd[0].res     = 0;
    prd[0].bytes   = (uint32_t)count * 512u - 1u;

    PW(p, PxIS, 0xFFFFFFFFu);
    PW(p, PxSERR, 0xFFFFFFFFu);
    PW(p, PxCI, ci | (1u << slot));

    uint32_t tfd = 0;
    if (!cmd_wait(p, slot, 1000000, &tfd)) {
        if (p->errs < 255) p->errs++;
        a_com1("[ahci] cmd err "); a_com1(write ? "wr" : "rd");
        a_com1(" lba="); a_num(lba);
        a_com1(" n="); a_num((uint32_t)count);
        a_com1(" ci="); a_hex(PR(p, PxCI));
        a_com1(" tfd="); a_hex(tfd);
        a_com1(" cmd="); a_hex(PR(p, PxCMD));
        a_com1(" is="); a_hex(PR(p, PxIS));
        a_com1(" serr="); a_hex(PR(p, PxSERR));
        a_com1("\n");
        /* soft-reset the port and retry the command exactly once */
        port_stop(p);
        PW(p, PxIS, 0xFFFFFFFFu);
        PW(p, PxSERR, 0xFFFFFFFFu);
        PW(p, PxCI, 0);
        if (!port_start(p)) return -1;
        PW(p, PxCI, 1u << slot);
        if (!cmd_wait(p, slot, 1000000, &tfd)) {
            if (p->errs < 255) p->errs++;
            return -1;
        }
    }
    p->errs = 0;
    return 0;
}

int ahci_read_sectors(uint32_t lba, uint8_t count, void *buf) {
    return ahci_cmd(CMD_READ_DMA_EXT, lba, count, buf, 0);
}
int ahci_write_sectors(uint32_t lba, uint8_t count, const void *buf) {
    return ahci_cmd(CMD_WRITE_DMA_EXT, lba, count, (void *)buf, 1);
}
uint32_t ahci_total_sectors(void) {
    if (cur_enum < 0 || cur_enum >= nports) return 0;
    return ports[enum_ports[cur_enum]].sectors;
}

int ahci_select_port(int idx) {
    if (idx < 0 || idx >= nports || !ports[enum_ports[idx]].usable) return -1;
    cur_enum = idx;
    return 0;
}
