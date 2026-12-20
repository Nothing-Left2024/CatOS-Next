/* mouse.c - PS/2 mouse (8042 auxiliary device) for the CatOS CDE.
 *
 * Two paths feed the same packet assembler:
 *   - IRQ12 (mouse_irq()) drains the controller as soon as a packet lands.
 *     This is what keeps the pointer smooth: a full-screen CDE redraw can
 *     take longer than the 8042's small output queue, and a purely polled
 *     driver silently loses packets while the CPU is busy painting.  The
 *     symptom was a cursor that only moved a fraction of the hand travel
 *     on the VMware/SVGA path, where blits are slow.
 *   - mouse_poll() is the fallback for contexts that run with interrupts
 *     disabled (system calls, mode switches) and the periodic pump used by
 *     cde_poll_event().
 *
 * The 8042 output buffer is shared with the keyboard.  Two rules keep the
 * two devices from starving each other:
 *   - mouse_poll() never stops on a keyboard byte: it hands the byte to
 *     kb_push_scancode() and keeps draining.
 *   - kb_getkey() hands mouse bytes back through mouse_push_byte() instead of
 *     discarding them, so moving the mouse while a program waits for a key
 *     does not corrupt the packet stream.
 *
 * Packet framing: byte 0 always has bit 3 set.  A dropped byte (VMware's PS/2
 * emulation under load, or a reset in the middle of a packet) used to shift
 * the stream by one forever, so the driver now verifies bit 3 and resyncs.
 */

#include "mouse.h"
#include "keyboard.h"
#include "io.h"
#include "gfx.h"
#include "dpc.h"
#include "ioapic.h"

#define MOUSE_PORT_DATA  0x60
#define MOUSE_PORT_STAT  0x64

static int m_x = 160, m_y = 100;
static int m_buttons = 0;
static int m_dx = 0, m_dy = 0;
static int m_left_edge = 0;
static int m_prev_left = 0;

/* movement scaling: screen px = PS/2 count * num / den, residue carried */
static int      m_num = 1, m_den = 1;
static int      m_res_x = 0, m_res_y = 0;

/* PS/2 packets are 3 bytes; IntelliMouse (wheel) devices answer the magic
 * sequence with ID 0x03 and then send 4 bytes, the 4th carrying a signed
 * 4-bit wheel delta.  pkt_len drives the assembler so a wheel mouse never
 * leaves a stray byte that would shift every later packet. */
static int pkt[4];
static int pkt_n = 0;
static int pkt_len = 3;
static int m_wheel = 0;
static int has_wheel = 0;

volatile uint32_t mouse_irq_count = 0;   /* IRQ12 entries, for diagnostics */
volatile uint32_t mouse_pkt_count = 0;   /* complete packets decoded */

/* ---- 8042 helpers -------------------------------------------------- */

static int status(void) { return inb(MOUSE_PORT_STAT); }

static void wait_input_idle(void) {
    for (int i = 0; i < 100000; i++)
        if (!(status() & 0x02)) return;
}

static int read_byte(void) {
    for (int i = 0; i < 100000; i++)
        if (status() & 0x01) return inb(MOUSE_PORT_DATA);
    return -1;
}

static void write_ctrl(uint8_t v) {
    wait_input_idle();
    outb(MOUSE_PORT_STAT, v);
}

static void write_data(uint8_t v) {
    wait_input_idle();
    outb(MOUSE_PORT_DATA, v);
}

/* Send one command to the auxiliary device and wait for its ACK (0xFA).
 * Returns 1 on ACK, 0 when the device is absent or answered with an error. */
static int aux_cmd(uint8_t cmd) {
    write_ctrl(0xD4);
    write_data(cmd);
    for (int i = 0; i < 100000; i++) {
        if (!(status() & 0x01)) continue;
        int b = inb(MOUSE_PORT_DATA);
        if (b == 0xFA) return 1;        /* ACK */
        if (b == 0xFE) {                /* RESEND: retry the command */
            write_ctrl(0xD4);
            write_data(cmd);
        }
    }
    return 0;
}

static int aux_cmd_arg(uint8_t cmd, uint8_t arg) {
    if (!aux_cmd(cmd)) return 0;
    write_ctrl(0xD4);
    write_data(arg);
    for (int i = 0; i < 100000; i++) {
        if (!(status() & 0x01)) continue;
        if (inb(MOUSE_PORT_DATA) == 0xFA) return 1;
    }
    return 0;
}

/* Minimal COM1 diagnostic for wheel detection (net.c owns the main one,
 * but this file is linked independently of it). */
static void m_com1_str(const char *s) {
    for (; *s; s++) {
        for (int i = 0; i < 100000; i++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)*s);
    }
}
static void m_com1_num(int v) {
    char t[12]; int n = 0;
    if (v == 0) { m_com1_str("0"); return; }
    while (v > 0 && n < 11) { t[n++] = (char)('0' + v % 10); v /= 10; }
    while (n > 0) { for (int i = 0; i < 100000; i++) if (inb(0x3F8 + 5) & 0x20) break;
                    outb(0x3F8, (uint8_t)t[--n]); }
}

void mouse_set_speed(int num, int den) {
    if (num <= 0 || den <= 0 || num > 64 || den > 64) return;
    m_num = num;
    m_den = den;
    m_res_x = 0;
    m_res_y = 0;
}

void mouse_init(void) {
    /* flush any stale controller bytes */
    while (status() & 0x01) inb(MOUSE_PORT_DATA);

    write_ctrl(0xA8);          /* enable auxiliary (mouse) interface */

    /* Controller config byte: clocks enabled, both IRQ bits clear while the
     * device is being (re)configured.  IRQ12 is switched on at the very end
     * -- otherwise the ACK/BAT bytes below would be eaten by the interrupt
     * handler and the command stream would desynchronise. */
    write_ctrl(0x20);
    int cfg = read_byte();
    if (cfg >= 0) {
        cfg &= ~0x03;          /* IRQ1 / IRQ12 off during init */
        cfg &= ~0x30;          /* both clocks enabled */
        write_ctrl(0x60);
        write_data((uint8_t)cfg);
    }

    pkt_n = 0;

    /* Reset.  The device answers ACK (0xFA), then BAT result (0xAA), then
     * its device id (0x00, or 0x03 for the wheel variant).  Reading them in
     * the wrong order leaves one byte in the controller and every later
     * command is acknowledged one response late -- which is exactly how the
     * previous version ended up never enabling data reporting: the pointer
     * then does not move at all. */
    write_ctrl(0xD4);
    write_data(0xFF);
    int ack = read_byte();     /* 0xFA */
    int bat = read_byte();     /* 0xAA */
    int id  = read_byte();     /* 0x00 / 0x03 */
    (void)ack;
    if (bat == 0xAA && (id == 0x00 || id == 0x03)) {
        /* Defaults first (0xF6 clears the reporting flag), then detect the
         * wheel, then enable reporting, and only then the optional tuning.
         * Enabling before the tuning guarantees the pointer works even on a
         * device that rejects 0xE8/0xF3 with 0xFE; QEMU and VMware accept
         * all of them. */
        aux_cmd(0xF6);                 /* set defaults */

        /* IntelliMouse magic: 0xF3 with sample rates 200, 100, 80 puts the
         * device into wheel-reporting mode; 0xF2 then returns device ID 3.
         * Must be done while data reporting is OFF, otherwise the ACK/ID
         * bytes collide with motion packets in the 8042 queue.  QEMU's PS/2
         * mouse and VMware's VMMouse passthrough both implement this. */
        if (aux_cmd_arg(0xF3, 200) && aux_cmd_arg(0xF3, 100) &&
            aux_cmd_arg(0xF3, 80)) {
            write_ctrl(0xD4);
            write_data(0xF2);          /* read device ID */
            for (int i = 0; i < 100000; i++) {
                if (!(status() & 0x01)) continue;
                int b = inb(MOUSE_PORT_DATA);
                if (b != 0xFA) continue;           /* skip the ACK */
                int dev_id = read_byte();
                if (dev_id == 0x03) {
                    has_wheel = 1; pkt_len = 4;
                    m_com1_str("[mouse] IntelliMouse wheel detected (4-byte packets)\n");
                } else {
                    m_com1_str("[mouse] no wheel (id=");
                    m_com1_num(dev_id); m_com1_str("), 3-byte packets\n");
                }
                break;
            }
            aux_cmd_arg(0xF3, 100);    /* sane sample rate after detection */
        }

        aux_cmd(0xF4);                 /* enable data reporting */
        aux_cmd_arg(0xE8, 0x03);       /* resolution: 8 counts/mm */
        aux_cmd_arg(0xF3, 0xC8);       /* sample rate: 200 reports/s */
    } else {
        pkt_len = 3;
        has_wheel = 0;
    }

    m_x = 160; m_y = 100;
    m_buttons = 0; m_dx = 0; m_dy = 0; m_left_edge = 0; m_prev_left = 0;
    m_res_x = 0; m_res_y = 0;
    m_wheel = 0;
    pkt_n = 0;

    /* Drop whatever the device queued while reporting was being enabled;
     * a partial packet here would shift the stream.  Then turn IRQ12 on:
     * from now on the handler drains the queue even while the CDE paints. */
    while (status() & 0x01) inb(MOUSE_PORT_DATA);
    write_ctrl(0x20);
    cfg = read_byte();
    if (cfg >= 0) {
        cfg |= 0x02;           /* auxiliary interrupt (IRQ12) on */
        cfg &= ~0x01;          /* keyboard IRQ stays off (polled) */
        cfg &= ~0x30;          /* both clocks enabled */
        write_ctrl(0x60);
        write_data((uint8_t)cfg);
    }
    ioapic_unmask(12);       /* N1.4: line is now serviced through the IOAPIC */
}

/* N1.6: the IRQ12 handler only drains the 8042 into a small ring; packet
 * decoding / state mutation runs in the DPC after the EOI.  The drain is
 * still inside the ISR because the 8042 deasserts the line when its
 * output buffer is empty. */
#define MOUSE_RING 64
static uint8_t mouse_ring[MOUSE_RING];
static volatile int mouse_ring_head, mouse_ring_tail;

static void mouse_dpc_fn(void *arg) {
    (void)arg;
    for (;;) {
        uint32_t fl = irq_save();
        if (mouse_ring_tail == mouse_ring_head) { irq_restore(fl); break; }
        uint8_t b = mouse_ring[mouse_ring_tail];
        mouse_ring_tail = (mouse_ring_tail + 1) % MOUSE_RING;
        irq_restore(fl);
        mouse_push_byte(b);
    }
}

static dpc_t mouse_dpc = { 0, mouse_dpc_fn, 0, -1, 0 };

void mouse_irq(void) {
    mouse_irq_count++;
    for (int i = 0; i < 32; i++) {
        int st = status();
        if (!(st & 0x01)) break;
        uint8_t b = (uint8_t)inb(MOUSE_PORT_DATA);
        if (st & 0x20) {
            int nh = (mouse_ring_head + 1) % MOUSE_RING;
            if (nh != mouse_ring_tail) {
                mouse_ring[mouse_ring_head] = b;
                mouse_ring_head = nh;
            }
        } else {
            kb_push_scancode(b);
        }
    }
    dpc_queue_irq(12, &mouse_dpc);
}

static void clamp_pos(void) {
    /* The screen grew to 640x480 (see gfx.h); clamping to the old 320x200
     * box confined the pointer to the top-left quarter. */
    if (m_x < 0) m_x = 0;
    if (m_x >= GFX_W) m_x = GFX_W - 1;
    if (m_y < 0) m_y = 0;
    if (m_y >= GFX_H) m_y = GFX_H - 1;
}

/* Apply one PS/2 movement count pair with the configured scaling. */
static void apply_motion(int dx, int dy) {
    m_res_x += dx * m_num;
    m_res_y += dy * m_num;
    int sx = m_res_x / m_den;
    int sy = m_res_y / m_den;
    m_res_x -= sx * m_den;
    m_res_y -= sy * m_den;

    m_dx += sx;
    m_dy += sy;
    m_x += sx;
    m_y -= sy;                 /* PS/2 Y grows upward, screen Y grows down */
    clamp_pos();
}

static void decode_packet(void) {
    uint8_t b0 = (uint8_t)pkt[0];

    /* byte 0 always has bit 3 set; if it does not, the stream is one or more
     * bytes out of phase (dropped byte, reset mid-packet).  Shift the window
     * by one byte and retry instead of misreading a delta byte as flags. */
    if (!(b0 & 0x08)) {
        /* Shift by one for a 3-byte packet, by two for the 4-byte wheel
         * format (the extra byte is the last one). */
        if (pkt_len == 4) {
            pkt[0] = pkt[1]; pkt[1] = pkt[2]; pkt[2] = pkt[3];
            pkt_n = 3;
        } else {
            pkt[0] = pkt[1];
            pkt[1] = pkt[2];
            pkt_n = 2;
        }
        return;
    }

    /* overflow bits: the delta is not representable, drop this packet */
    if (b0 & 0xC0) { pkt_n = 0; return; }

    apply_motion((int)(int8_t)(uint8_t)pkt[1], (int)(int8_t)(uint8_t)pkt[2]);
    mouse_pkt_count++;

    /* 4th byte = signed wheel delta (low nibble, two's complement).
     * Positive = rolled up toward the screen top.  Accumulate: the CDE
     * reads and clears it once per poll, so fast multi-notch rolls are not
     * lost between frames. */
    if (pkt_len == 4) {
        int z = pkt[3] & 0x0F;
        if (z & 0x08) z -= 16;
        m_wheel += z;
    }

    int bt = b0 & 0x07;
    int left = bt & MOUSE_LEFT;
    if (left && !m_prev_left) m_left_edge = 1;
    m_prev_left = left;
    m_buttons = bt;
    pkt_n = 0;
}

/* Feed one byte into the packet assembler.  Shared by mouse_poll(), the
 * IRQ12 handler and kb_getkey() (which reads the same 8042 buffer), so the
 * assembler state is updated with interrupts off. */
void mouse_push_byte(uint8_t b) {
    uint32_t fl = irq_save();
    if (pkt_n < pkt_len) pkt[pkt_n++] = b;
    else { pkt[0] = b; pkt_n = 1; }      /* desynchronised: restart frame */
    if (pkt_n == pkt_len) decode_packet();
    irq_restore(fl);
}

void mouse_poll(void) {
    /* The whole drain runs with interrupts off: reading 0x60 and pushing
     * the byte must be atomic with respect to IRQ12, otherwise the handler
     * can steal the next byte and the two bytes enter the assembler in the
     * wrong order. */
    uint32_t fl = irq_save();
    m_dx = 0; m_dy = 0;

    /* Drain up to 64 bytes: a 200 Hz mouse with a slow full-screen repaint
     * can leave more than one packet queued, and stopping at 16 used to make
     * the pointer lag behind the hand. */
    for (int i = 0; i < 64; i++) {
        int st = status();
        if (!(st & 0x01)) break;
        if (!(st & 0x20)) {
            /* keyboard byte: queue it for the keyboard reader and keep
             * draining, otherwise a held key stalls the pointer */
            kb_push_scancode((uint8_t)inb(MOUSE_PORT_DATA));
            continue;
        }
        mouse_push_byte((uint8_t)inb(MOUSE_PORT_DATA));
    }
    irq_restore(fl);
}

int mouse_x(void)        { return m_x; }
int mouse_y(void)        { return m_y; }
int mouse_buttons(void)  { return m_buttons; }
int mouse_dx(void)       { return m_dx; }
int mouse_dy(void)       { return m_dy; }
int mouse_left_just_pressed(void) {
    int e = m_left_edge;
    m_left_edge = 0;
    return e;
}
int mouse_wheel(void) {
    int w = m_wheel;
    m_wheel = 0;
    return w;
}
