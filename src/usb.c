/* usb.c - UHCI host controller + USB mass storage (Bulk-Only Transport).
 *
 * Why UHCI: it is the controller every QEMU i440fx machine, VMware and
 * VirtualBox expose with plain `-usb`, and a USB 2.0 stick run at full
 * speed is more than enough for a 320x200 OS.  EHCI/xHCI are detected but
 * not driven; `usb` says so instead of pretending there is no hardware.
 *
 * The driver is polled (no interrupts): a transfer is a small chain of
 * Transfer Descriptors hung off every frame-list entry, and the CPU spins
 * on the ACTIVE bit with a millisecond PIT delay.  That keeps the whole
 * thing independent of the interrupt/scheduler code.
 *
 * Layering:
 *   usb_init()          probe controller, reset ports, enumerate devices
 *   msc_*               SCSI commands over Bulk-Only Transport
 *   block_add_disk()    each LUN becomes hdN, so format/ls/installer work
 */
#include "usb.h"
#include "pci.h"
#include "io.h"
#include "mm.h"
#include "block.h"
#include <stdint.h>

/* ---- UHCI register offsets ------------------------------------------ */
#define UHCI_CMD      0x00
#define UHCI_STS      0x02
#define UHCI_INTR     0x04
#define UHCI_FRNUM    0x06
#define UHCI_FLBASE   0x08
#define UHCI_SOF      0x0C
#define UHCI_PORT     0x10

#define CMD_RS        0x0001
#define CMD_HCRESET   0x0002
#define CMD_GRESET    0x0004
#define CMD_CF        0x0040
#define CMD_MAXP      0x0080

#define PORT_CCS      0x0001
#define PORT_CSC      0x0002
#define PORT_PED      0x0004
#define PORT_PEDC     0x0008
#define PORT_LSD      0x0100
#define PORT_RST      0x0200

/* ---- TD status (UHCI 1.1 table 3-3) ---------------------------------
 * The status field occupies the UPPER half of the second dword: bit 16 is
 * the first reserved bit, 17 Bit Stuff, 18 CRC/Timeout, 19 NAK, 20 Babble,
 * 21 Data Buffer Error, 22 Stalled, 23 Active, 24 IOC, 25 Iso, 26 Low
 * Speed, 27-28 error counter, 29 Short Packet.  (Getting this wrong makes
 * the controller treat every TD as already retired, which looks exactly
 * like "device never answers".) */
#define TD_ACTIVE     0x00800000u
#define TD_STALLED    0x00400000u
#define TD_DBUFERR    0x00200000u
#define TD_BABBLE     0x00100000u
#define TD_NAK        0x00080000u
#define TD_CRCTIMEO   0x00040000u
#define TD_BITSTUFF   0x00020000u
#define TD_SPD        0x20000000u
#define TD_IOC        0x01000000u
#define TD_LS         0x04000000u
#define TD_ERR3       0x18000000u        /* error counter = 3 (bits 27-28) */
#define TD_ERR_MASK   (TD_STALLED | TD_DBUFERR | TD_BABBLE | TD_CRCTIMEO | TD_BITSTUFF)

#define PID_OUT       0xE1
#define PID_IN        0x69
#define PID_SETUP     0x2D

#define TD_MAX        120

typedef struct {
    volatile uint32_t link;
    volatile uint32_t status;
    volatile uint32_t token;
    volatile uint32_t buffer;
} uhci_td_t;

/* ---- controller state ------------------------------------------------ */
typedef struct {
    int      ok;
    uint16_t io;
    uint8_t  bus, dev, fn;
    int      nports;
    int      port_used[8];
} uhci_t;

static uhci_t hc;
static uint32_t *frame_list;          /* 4 KiB, 1024 entries */
static uhci_td_t *td_pool;            /* 4 KiB, 128 TDs */
static int td_used;

static volatile uint8_t setup_pkt[8] __attribute__((aligned(16)));

/* ---- device / mass storage state ------------------------------------- */
typedef struct {
    int      used;
    int      addr;
    int      ep_in, ep_out;
    int      mps_in, mps_out;
    int      ep0_mps;
    int      port;
    uint32_t sectors;
    int      disk;                    /* block disk index */
    char     vendor[9];
    char     product[17];
} usbdev_t;

static usbdev_t mscs[USB_MAX_MSC];
static int nmsc;
static int next_addr = 1;

static char ulog[160];
static int  ulog_n;
static const char *uerr = "";

static void log_add(const char *s) {
    for (; s && *s && ulog_n < (int)sizeof(ulog) - 1; s++) ulog[ulog_n++] = *s;
    ulog[ulog_n] = 0;
}

/* ---- serial diagnostics (COM1) --------------------------------------
 * USB bring-up failures are invisible on a 320x200 screen and the panel
 * cannot be typed into during a headless run, so every step is mirrored to
 * COM1.  `usb` still shows the short version. */
static void ucom(const char *s) {
    for (; s && *s; s++) {
        for (int i = 0; i < 10000; i++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*s);
    }
}
static void ucom_hex(uint32_t v) {
    const char *h = "0123456789abcdef";
    char b[11];
    b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) b[2 + i] = h[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    ucom(b);
}

/* ---- time ------------------------------------------------------------ */
static void wait_ms(int ms) {
    for (int i = 0; i < ms; i++) {
        outb(0x43, 0x00);
        uint16_t prev = (uint16_t)(inb(0x40) | (inb(0x40) << 8));
        uint32_t acc = 0;
        while (acc < 1193u) {                 /* 1.193 MHz / 1000 */
            outb(0x43, 0x00);
            uint16_t cur = (uint16_t)(inb(0x40) | (inb(0x40) << 8));
            acc += (uint16_t)(prev - cur);
            prev = cur;
        }
    }
}

static uint16_t ur(int reg) { return inw((uint16_t)(hc.io + reg)); }
static void uw(int reg, uint16_t v) { outw((uint16_t)(hc.io + reg), v); }

/* ---- TD helpers ------------------------------------------------------ */
static uhci_td_t *td_alloc(void) {
    if (td_used >= TD_MAX) return 0;
    uhci_td_t *t = &td_pool[td_used++];
    t->link = 1;                 /* terminate */
    t->status = 0;
    t->token = 0;
    t->buffer = 0;
    return t;
}

static void td_fill(uhci_td_t *t, int pid, int dev, int ep, int toggle,
                    const void *buf, int len) {
    t->status = TD_ACTIVE | TD_ERR3;
    t->token = (uint32_t)pid |
               ((uint32_t)(dev & 0x7F) << 8) |
               ((uint32_t)(ep & 0x0F) << 15) |
               (toggle ? (1u << 19) : 0u) |
               ((uint32_t)(len - 1) << 21);
    t->buffer = (uint32_t)buf;
}

static void td_chain(uhci_td_t *a, uhci_td_t *b) {
    a->link = (uint32_t)b | 0x4;     /* Vf: follow immediately */
}

/* Hand a chain to the controller and wait for it to finish.  Every frame
 * list entry points at the head, so the transfer starts on the next frame
 * instead of waiting up to 1024 ms for entry 0 to come round again. */
static uint32_t dbg_st, dbg_tok, dbg_tail, dbg_ms;

static int td_run(uhci_td_t *head, uhci_td_t *tail, int timeout_ms) {
    if (!head || !tail) return -1;
    for (int i = 0; i < 1024; i++) frame_list[i] = (uint32_t)head;

    int rc = -1;
    for (int ms = 0; ms < timeout_ms; ms++) {
        if (!(tail->status & TD_ACTIVE)) { rc = 0; break; }
        int bad = 0;
        uhci_td_t *t = head;
        for (;;) {
            if (t->status & TD_ERR_MASK) { bad = 1; break; }
            if (t == tail) break;
            if (t->link & 1) break;
            t = (uhci_td_t *)(t->link & ~0xFu);
        }
        if (bad) break;
        dbg_ms = (uint32_t)ms;
        wait_ms(1);
    }
    for (int i = 0; i < 1024; i++) frame_list[i] = 1;   /* detach */
    dbg_st = head->status; dbg_tok = head->token; dbg_tail = tail->status;

    if (rc == 0) {                       /* completed: verify every TD */
        uhci_td_t *t = head;
        for (;;) {
            if (t->status & TD_ERR_MASK) { rc = -1; break; }
            if (t == tail) break;
            if (t->link & 1) break;
            t = (uhci_td_t *)(t->link & ~0xFu);
        }
    }
    if (rc != 0) uerr = "transfer error (stall/timeout)";
    return rc;
}

/* ---- control transfers ---------------------------------------------- */
static int ctrl_xfer(int dev, int mps, uint8_t bm, uint8_t req,
                     uint16_t val, uint16_t idx, void *data, int len) {
    if (mps < 8) mps = 8;
    if (mps > 64) mps = 64;
    td_used = 0;

    setup_pkt[0] = bm; setup_pkt[1] = req;
    setup_pkt[2] = (uint8_t)val; setup_pkt[3] = (uint8_t)(val >> 8);
    setup_pkt[4] = (uint8_t)idx; setup_pkt[5] = (uint8_t)(idx >> 8);
    setup_pkt[6] = (uint8_t)len; setup_pkt[7] = (uint8_t)(len >> 8);

    uhci_td_t *head = td_alloc();
    if (!head) return -1;
    td_fill(head, PID_SETUP, dev, 0, 0, (const void *)setup_pkt, 8);
    uhci_td_t *last = head;
    int toggle = 1;
    int in = (bm & 0x80) != 0;

    /* data stage, one TD per max-packet chunk */
    if (len > 0 && data) {
        uint8_t *p = (uint8_t *)data;
        int left = len;
        while (left > 0) {
            int n = left > mps ? mps : left;
            uhci_td_t *t = td_alloc();
            if (!t) return -1;
            td_fill(t, in ? PID_IN : PID_OUT, dev, 0, toggle, p, n);
            toggle ^= 1;
            td_chain(last, t);
            last = t;
            p += n;
            left -= n;
        }
    }

    /* status stage: opposite direction, zero length, DATA1 */
    uhci_td_t *st = td_alloc();
    if (!st) return -1;
    td_fill(st, in ? PID_OUT : PID_IN, dev, 0, 1, 0, 0);
    td_chain(last, st);

    return td_run(head, st, 300);
}

static int ctrl_in(int dev, int mps, uint8_t bm, uint8_t req, uint16_t val,
                   uint16_t idx, void *buf, int len) {
    return ctrl_xfer(dev, mps, bm, req, val, idx, buf, len);
}
static int ctrl_out(int dev, int mps, uint8_t bm, uint8_t req, uint16_t val,
                    uint16_t idx, void *buf, int len) {
    return ctrl_xfer(dev, mps, bm, req, val, idx, buf, len);
}

/* ---- bulk transfers -------------------------------------------------- */
static int bulk_xfer(usbdev_t *d, int ep, int in, const void *buf, int len, int *toggle) {
    if (len <= 0) return 0;
    int mps = in ? d->mps_in : d->mps_out;
    if (mps < 8) mps = 64;
    if (mps > 64) mps = 64;
    td_used = 0;

    uhci_td_t *head = 0, *last = 0;
    const uint8_t *p = (const uint8_t *)buf;
    int left = len;
    while (left > 0) {
        int n = left > mps ? mps : left;
        uhci_td_t *t = td_alloc();
        if (!t) return -1;
        td_fill(t, in ? PID_IN : PID_OUT, d->addr, ep, *toggle, p, n);
        *toggle ^= 1;
        if (!head) head = t; else td_chain(last, t);
        last = t;
        p += n;
        left -= n;
    }
    return td_run(head, last, 1000);
}

/* ---- helper: read a descriptor --------------------------------------- */
static int get_descriptor(int addr, int mps, uint8_t type, uint8_t idx,
                          void *buf, int len) {
    return ctrl_in(addr, mps, 0x80, 6, (uint16_t)((type << 8) | idx), 0, buf, len);
}

/* ---- mass storage (Bulk-Only Transport) ----------------------------- */
typedef struct {
    uint32_t sig;
    uint32_t tag;
    uint32_t data_len;
    uint8_t  flags;
    uint8_t  lun;
    uint8_t  cb_len;
    uint8_t  cb[16];
} __attribute__((packed)) cbw_t;

typedef struct {
    uint32_t sig;
    uint32_t tag;
    uint32_t residue;
    uint8_t  status;
} __attribute__((packed)) csw_t;

static cbw_t cbw __attribute__((aligned(32)));
static csw_t csw __attribute__((aligned(32)));
static uint32_t msc_tag = 1;

static int msc_cmd(usbdev_t *d, const uint8_t *cb, int cblen,
                   void *data, uint32_t len, int in) {
    cbw.sig = 0x43425355u;
    cbw.tag = msc_tag++;
    cbw.data_len = len;
    cbw.flags = in ? 0x80 : 0x00;
    cbw.lun = 0;
    cbw.cb_len = (uint8_t)cblen;
    for (int i = 0; i < 16; i++) cbw.cb[i] = i < cblen ? cb[i] : 0;

    int tog = 0;
    if (bulk_xfer(d, d->ep_out, 0, &cbw, 31, &tog) != 0) {
        uerr = "CBW failed";
        return -1;
    }
    if (len > 0 && data) {
        tog = 1;
        if (bulk_xfer(d, in ? d->ep_in : d->ep_out, in, data, (int)len, &tog) != 0) {
            uerr = in ? "data-in failed" : "data-out failed";
            return -1;
        }
    }
    /* CSW is always DATA1 per the BOT spec */
    tog = 1;
    if (bulk_xfer(d, d->ep_in, 1, &csw, 13, &tog) != 0) {
        uerr = "CSW failed";
        return -1;
    }
    if (csw.sig != 0x53425355u) { uerr = "bad CSW signature"; return -1; }
    if (csw.status != 0) {
        uerr = csw.status == 1 ? "SCSI command failed" : "SCSI phase error";
        return -1;
    }
    return 0;
}

static void be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);  p[3] = (uint8_t)v;
}

static int msc_test_unit(usbdev_t *d) {
    uint8_t cb[6] = { 0x00, 0, 0, 0, 0, 0 };
    return msc_cmd(d, cb, 6, 0, 0, 0);
}

static int msc_inquiry(usbdev_t *d) {
    uint8_t cb[6] = { 0x12, 0, 0, 0, 36, 0 };
    uint8_t buf[36];
    if (msc_cmd(d, cb, 6, buf, 36, 1) != 0) return -1;
    for (int i = 0; i < 8; i++) d->vendor[i] = (char)buf[8 + i];
    d->vendor[8] = 0;
    for (int i = 0; i < 16; i++) d->product[i] = (char)buf[16 + i];
    d->product[16] = 0;
    for (int i = 7; i >= 0 && d->vendor[i] == ' '; i--) d->vendor[i] = 0;
    for (int i = 15; i >= 0 && d->product[i] == ' '; i--) d->product[i] = 0;
    return 0;
}

static int msc_capacity(usbdev_t *d) {
    uint8_t cb[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    uint8_t buf[8];
    if (msc_cmd(d, cb, 10, buf, 8, 1) != 0) return -1;
    uint32_t last = ((uint32_t)buf[0] << 24) | ((uint32_t)buf[1] << 16) |
                    ((uint32_t)buf[2] << 8) | buf[3];
    uint32_t bsz  = ((uint32_t)buf[4] << 24) | ((uint32_t)buf[5] << 16) |
                    ((uint32_t)buf[6] << 8) | buf[7];
    if (bsz != 512) { uerr = "logical block size is not 512"; return -1; }
    d->sectors = last + 1u;
    return 0;
}

/* bounce buffer: sector I/O goes through it because a TD buffer pointer
 * must be 16-byte aligned and callers hand us arbitrary stack addresses */
static uint8_t bounce[4096] __attribute__((aligned(64)));

int usb_msc_read(int i, uint32_t lba, uint8_t count, void *buf) {
    if (i < 0 || i >= nmsc || !mscs[i].used) return -1;
    usbdev_t *d = &mscs[i];
    uint8_t *out = (uint8_t *)buf;
    while (count > 0) {
        int n = count > 8 ? 8 : count;             /* 4 KiB per command */
        uint8_t cb[10] = { 0x28, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        be32(cb + 2, lba);
        cb[7] = (uint8_t)(n >> 8);
        cb[8] = (uint8_t)n;
        if (msc_cmd(d, cb, 10, bounce, (uint32_t)n * 512u, 1) != 0) return -1;
        for (int k = 0; k < n * 512; k++) out[k] = bounce[k];
        out += n * 512;
        lba += (uint32_t)n;
        count = (uint8_t)(count - n);
    }
    return 0;
}

int usb_msc_write(int i, uint32_t lba, uint8_t count, const void *buf) {
    if (i < 0 || i >= nmsc || !mscs[i].used) return -1;
    usbdev_t *d = &mscs[i];
    const uint8_t *in = (const uint8_t *)buf;
    while (count > 0) {
        int n = count > 8 ? 8 : count;
        for (int k = 0; k < n * 512; k++) bounce[k] = in[k];
        uint8_t cb[10] = { 0x2A, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
        be32(cb + 2, lba);
        cb[7] = (uint8_t)(n >> 8);
        cb[8] = (uint8_t)n;
        if (msc_cmd(d, cb, 10, bounce, (uint32_t)n * 512u, 0) != 0) return -1;
        in += n * 512;
        lba += (uint32_t)n;
        count = (uint8_t)(count - n);
    }
    return 0;
}

/* ---- enumeration ----------------------------------------------------- */
static int parse_config(usbdev_t *d, const uint8_t *cfg, int total) {
    int off = 0;
    int in_msc_if = 0;
    while (off + 2 <= total) {
        int blen = cfg[off];
        int type = cfg[off + 1];
        if (blen < 2 || off + blen > total) break;
        if (type == 4 && blen >= 9) {                    /* interface */
            uint8_t cls = cfg[off + 5], sub = cfg[off + 6], proto = cfg[off + 7];
            in_msc_if = (cls == 0x08 && sub == 0x06 && proto == 0x50);
        } else if (type == 5 && blen >= 7 && in_msc_if) { /* endpoint */
            uint8_t epa = cfg[off + 2];
            uint8_t attr = cfg[off + 3] & 0x03;
            int mps = cfg[off + 4] | (cfg[off + 5] << 8);
            mps &= 0x7FF;
            if (attr == 0x02) {
                if (epa & 0x80) { d->ep_in = epa & 0x0F; d->mps_in = mps; }
                else            { d->ep_out = epa & 0x0F; d->mps_out = mps; }
            }
        }
        off += blen;
    }
    return (d->ep_in && d->ep_out) ? 0 : -1;
}

static int setup_msc(usbdev_t *d) {
    /* class requests: Bulk-Only reset + Get Max LUN */
    if (ctrl_out(d->addr, d->ep0_mps, 0x21, 0xFF, 0, 0, 0, 0) != 0)
        return -1;
    uint8_t lun = 0;
    ctrl_in(d->addr, d->ep0_mps, 0xA1, 0xFE, 0, 0, &lun, 1);   /* optional */

    for (int tries = 0; tries < 3; tries++) {
        if (msc_test_unit(d) == 0) break;
        wait_ms(20);
    }
    if (msc_inquiry(d) != 0) return -1;
    if (msc_capacity(d) != 0) return -1;
    return 0;
}

/* Enumerate the device on `port` (which has just been reset). */
static void enum_port(int port) {
    uint8_t desc[64];
    int addr0_mps = 8;

    td_used = 0;
    if (get_descriptor(0, 8, 1, 0, desc, 8) != 0) {
        log_add("port: no device descriptor; ");
        ucom("[usb] setup desc failed st="); ucom_hex(dbg_st);
        ucom(" tok="); ucom_hex(dbg_tok);
        ucom(" tail="); ucom_hex(dbg_tail);
        ucom(" ms="); ucom_hex(dbg_ms);
        ucom(" portsc="); ucom_hex(ur(UHCI_PORT + port * 2));
        ucom(" sts="); ucom_hex(ur(UHCI_STS));
        ucom("\n");
        return;
    }
    addr0_mps = desc[7] ? desc[7] : 8;
    if (addr0_mps > 64) addr0_mps = 64;

    int addr = next_addr++;
    if (addr > 127) { next_addr = 1; addr = next_addr++; }
    if (ctrl_out(0, addr0_mps, 0x00, 5, (uint16_t)addr, 0, 0, 0) != 0) {
        log_add("set-address failed; ");
        return;
    }
    wait_ms(5);

    if (get_descriptor(addr, addr0_mps, 1, 0, desc, 18) != 0) return;

    usbdev_t *d = 0;
    if (nmsc < USB_MAX_MSC) {
        d = &mscs[nmsc];
        for (unsigned i = 0; i < sizeof(*d); i++) ((uint8_t *)d)[i] = 0;
        d->addr = addr;
        d->ep0_mps = addr0_mps;
        d->port = port;
    }

    uint8_t c9[9];
    if (get_descriptor(addr, addr0_mps, 2, 0, c9, 9) != 0) return;
    int total = c9[2] | (c9[3] << 8);
    if (total < 9 || total > 256) return;
    uint8_t cfg[256];
    if (get_descriptor(addr, addr0_mps, 2, 0, cfg, total) != 0) return;

    if (!d) return;
    if (parse_config(d, cfg, total) != 0) {
        log_add("not mass storage; ");
        return;
    }
    if (ctrl_out(addr, addr0_mps, 0x00, 9, 1, 0, 0, 0) != 0) {
        log_add("set-config failed; ");
        return;
    }
    wait_ms(10);
    if (setup_msc(d) != 0) {
        log_add(d->vendor[0] ? d->vendor : "device");
        log_add(": ");
        log_add(uerr);
        log_add("; ");
        return;
    }
    d->used = 1;
    d->disk = block_add_disk("usb", nmsc, d->sectors);
    hc.port_used[port] = 1;
    nmsc++;
    log_add(d->vendor);
    log_add(" ");
    log_add(d->product);
    log_add(" ok; ");
}

static void port_reset(int p) {
    uint16_t v = ur(UHCI_PORT + p * 2);
    ucom("[usb] port reset in="); ucom_hex(v); ucom("\n");
    /* Clear PED before the reset: writing the old value back after it would
     * write PED=0 and disable the port the controller just enabled. */
    uw(UHCI_PORT + p * 2, (uint16_t)((v & ~PORT_PED) | PORT_RST));
    wait_ms(60);
    v = ur(UHCI_PORT + p * 2);                 /* PED is set by the HC now */
    uw(UHCI_PORT + p * 2, (uint16_t)((v & ~PORT_RST) | PORT_CSC | PORT_PEDC));
    wait_ms(30);
    v = ur(UHCI_PORT + p * 2);
    if ((v & PORT_CCS) && !(v & PORT_PED)) {
        uw(UHCI_PORT + p * 2, (uint16_t)(v | PORT_PED));
        wait_ms(10);
    }
    ucom("[usb] port reset out="); ucom_hex(ur(UHCI_PORT + p * 2)); ucom("\n");
}

/* ---- init ------------------------------------------------------------ */
int usb_init(void) {
    uint8_t b, dv, fn;
    ulog_n = 0; ulog[0] = 0;
    uerr = "";

    if (!pci_find_class(0x0C, 0x03, 0x00, &b, &dv, &fn)) {
        /* EHCI present but not driven?  Say it plainly. */
        if (pci_find_class(0x0C, 0x03, 0x20, &b, &dv, &fn)) {
            uerr = "only an EHCI controller is present (UHCI driver only)";
            log_add(uerr);
        } else {
            log_add("no USB host controller");
        }
        return -1;
    }

    hc.bus = b; hc.dev = dv; hc.fn = fn;
    hc.io = (uint16_t)(pci_bar(b, dv, fn, 4) & ~1u);
    if (!hc.io) { uerr = "UHCI I/O BAR missing"; return -1; }
    uint32_t cmd = pci_cfg_read(b, dv, fn, PCI_COMMAND);
    pci_cfg_write(b, dv, fn, PCI_COMMAND, cmd | PCI_COMMAND_IO | PCI_COMMAND_MASTER);

    int np = (int)(pci_cfg_read(b, dv, fn, 0x60) & 0xFF);
    if (np < 1 || np > 8) np = 2;
    hc.nports = np;
    for (int i = 0; i < 8; i++) hc.port_used[i] = 0;

    /* global reset, then host controller reset */
    uw(UHCI_INTR, 0);
    uw(UHCI_CMD, CMD_GRESET);
    wait_ms(50);
    uw(UHCI_CMD, 0);
    wait_ms(10);
    uw(UHCI_CMD, CMD_HCRESET);
    for (int i = 0; i < 100 && (ur(UHCI_CMD) & CMD_HCRESET); i++) wait_ms(1);
    uw(UHCI_INTR, 0);
    uw(UHCI_STS, 0x3F);                 /* clear RW1C status bits */

    frame_list = (uint32_t *)pfa_alloc0();
    td_pool = (uhci_td_t *)pfa_alloc0();
    if (!frame_list || !td_pool) { uerr = "out of memory"; return -1; }
    for (int i = 0; i < 1024; i++) frame_list[i] = 1;

    uw(UHCI_FRNUM, 0);
    outl((uint16_t)(hc.io + UHCI_FLBASE), (uint32_t)frame_list);
    uw(UHCI_SOF, 64);
    uw(UHCI_CMD, CMD_RS | CMD_CF | CMD_MAXP);
    wait_ms(20);
    ucom("[usb] cmd="); ucom_hex(ur(UHCI_CMD));
    ucom(" sts="); ucom_hex(ur(UHCI_STS));
    ucom(" fl="); ucom_hex(ur(UHCI_FLBASE));
    ucom(" flbase="); ucom_hex((uint32_t)frame_list);
    ucom("\n");

    hc.ok = 1;
    log_add("UHCI up; ");

    for (int p = 0; p < hc.nports; p++) {
        uint16_t v = ur(UHCI_PORT + p * 2);
        uw(UHCI_PORT + p * 2, (uint16_t)(v | PORT_CSC | PORT_PEDC));  /* clear */
        if (!(v & PORT_CCS)) continue;
        if (v & PORT_LSD) { log_add("port"); continue; }   /* low speed: ignored */
        port_reset(p);
        v = ur(UHCI_PORT + p * 2);
        if (!(v & PORT_CCS)) continue;
        enum_port(p);
    }
    return hc.ok ? 0 : -1;
}

int usb_rescan(void) {
    if (!hc.ok) return 0;
    for (int p = 0; p < hc.nports; p++) {
        if (hc.port_used[p]) continue;
        uint16_t v = ur(UHCI_PORT + p * 2);
        uw(UHCI_PORT + p * 2, (uint16_t)(v | PORT_CSC | PORT_PEDC));
        if (!(v & PORT_CCS) || (v & PORT_LSD)) continue;
        port_reset(p);
        v = ur(UHCI_PORT + p * 2);
        if (!(v & PORT_CCS)) continue;
        enum_port(p);
    }
    return nmsc;
}

int usb_present(void) { return hc.ok; }
int usb_ctrl_count(void) { return hc.ok ? 1 : 0; }
int usb_port_count(void) { return hc.nports; }

const char *usb_ctrl_info(int i) {
    static char buf[48];
    if (!hc.ok || i != 0) return "none";
    int n = 0;
    const char *s = "UHCI ";
    while (*s && n < 40) buf[n++] = *s++;
    buf[n++] = (char)('0' + (hc.bus / 10) % 10);
    buf[n++] = (char)('0' + hc.bus % 10);
    buf[n++] = ':';
    buf[n++] = (char)('0' + (hc.dev / 10) % 10);
    buf[n++] = (char)('0' + hc.dev % 10);
    buf[n++] = '.';
    buf[n++] = (char)('0' + hc.fn);
    const char *p = "  ";
    while (*p && n < 44) buf[n++] = *p++;
    buf[n++] = (char)('0' + (hc.nports % 10));
    const char *q = " ports";
    while (*q && n < 47) buf[n++] = *q++;
    buf[n] = 0;
    return buf;
}

int usb_msc_count(void) { return nmsc; }

const char *usb_msc_name(int i) {
    static char buf[64];
    if (i < 0 || i >= nmsc) return "";
    int n = 0;
    const char *a = mscs[i].vendor, *b = mscs[i].product;
    while (*a && n < 20) buf[n++] = *a++;
    if (n && a != mscs[i].vendor) buf[n++] = ' ';
    while (*b && n < 58) buf[n++] = *b++;
    buf[n] = 0;
    return buf;
}

uint32_t usb_msc_sectors(int i) {
    if (i < 0 || i >= nmsc) return 0;
    return mscs[i].sectors;
}

const char *usb_log(void) { return ulog; }
const char *usb_last_error(void) { return uerr; }
