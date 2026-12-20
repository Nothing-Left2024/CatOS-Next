/* gfx.c - CatOS graphics layer: 320x200, 256 colours.
 *
 * Fully 32-bit (SVGA LFB on VMware, programmed mode 13h elsewhere), with
 * v0.9 double buffering: primitives draw into an off-screen buffer and
 * gfx_flush() copies only the dirty rectangles to video memory.  Window
 * client areas are separate buffers composited with gfx_blit(); a machine
 * too small for the back buffer falls back to direct drawing.
 */

#include "gfx.h"
#include "ttf.h"
#include "klog.h"
#include "io.h"
#include "paging.h"
#include "mm.h"

/* draw target: the VGA window at 0xA0000 (mode 13h) or, on machines with
 * a VMware SVGA device, its linear framebuffer.  `pitch` is the bytes per
 * scanline of the active target; both are set up by gfx_enter_mode13h(). */
static uint8_t *fb = (uint8_t *)0xA0000;
static int      pitch = 320;
/* where gfx_end_target() returns to; 0 = the screen */
static uint8_t *base_tgt;
static int      base_w, base_h;
/* the VGA window itself -- the plane-2 font snapshot always goes through
 * this pointer, even while drawing to the SVGA framebuffer */
static uint8_t *const vga_fb = (uint8_t *)0xA0000;
static int gfx_on = 0;

/* ---- double buffering + draw targets (v0.9) --------------------------
 * Every primitive draws into `draw`, NOT straight into video memory:
 *
 *   back == 0  -> no off-screen buffer (kmalloc failed on a tiny machine):
 *                 draw == fb, primitives write video RAM directly and
 *                 gfx_flush() is a no-op.  Behaviour is identical to
 *                 pre-v0.9, tearing included.
 *   back != 0  -> draw == back; gfx_flush() copies only the dirty
 *                 rectangles to video RAM, so a full redraw costs a few
 *                 64 KiB memcpys instead of thousands of visible writes.
 *
 * Window contents live in their own buffers and are composited into
 * `back` with gfx_blit(); gfx_set_target() redirects the primitives at
 * such a buffer.  All coordinates stay logical (320x200, scaled by
 * gscale on the way out), so existing code needs no changes. */
static uint8_t *back;
static int      back_pitch;
static uint8_t *draw;
static int      draw_pitch;
static int      draw_w, draw_h;              /* logical size of the target */
static int      clip_x0, clip_y0, clip_x1, clip_y1;

#define GFX_DIRTY_MAX 48
static struct { int x, y, w, h; } dirty_r[GFX_DIRTY_MAX];
static int      dirty_n;
static int      dirty_all;                   /* everything changed */

/* Pending bounding box for primitive drawing.  The primitives call
 * dirty_touch() for every run they paint; merging those touches into one
 * rectangle keeps the dirty list from overflowing (the software cursor
 * alone paints a hundred tiny runs per frame) while still guaranteeing
 * that nothing drawn into the back buffer is left unflushed.  Before this,
 * only gfx_clear()/gfx_blit() marked dirty, so widget painting and cursor
 * motion never reached video memory -- the desktop looked frozen. */
static int pd_x0, pd_y0, pd_x1, pd_y1, pd_valid;

static void dirty_touch(int x, int y, int w, int h) {
    if (!gfx_on || !back || draw != back) return;
    if (w <= 0 || h <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    if (w <= 0 || h <= 0) return;
    if (pd_valid) {
        if (x < pd_x0) pd_x0 = x;
        if (y < pd_y0) pd_y0 = y;
        if (x + w - 1 > pd_x1) pd_x1 = x + w - 1;
        if (y + h - 1 > pd_y1) pd_y1 = y + h - 1;
    } else {
        pd_x0 = x; pd_y0 = y; pd_x1 = x + w - 1; pd_y1 = y + h - 1;
        pd_valid = 1;
    }
}

static int gscale = 1;
static int gmode  = 0;          /* 0 = text, 1 = vga13h, 2 = svga */


static int screen_bpp = 8;         /* pixel format of the framebuffer */
static int fb_bpp     = 8;         /* pixel format of the CURRENT target */

static void set_screen_target(void) {
    fb_bpp = screen_bpp;
    if (back) { draw = back; draw_pitch = back_pitch; }
    else      { draw = fb;   draw_pitch = pitch;     }
    draw_w = GFX_W;
    draw_h = GFX_H;
    clip_x0 = 0;  clip_y0 = 0;
    clip_x1 = GFX_W - 1;  clip_y1 = GFX_H - 1;
}

/* mark a logical rectangle as changed; clipped to the screen */
void gfx_dirty(int x, int y, int w, int h) {
    if (!gfx_on || !back) return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > GFX_W) w = GFX_W - x;
    if (y + h > GFX_H) h = GFX_H - y;
    if (w <= 0 || h <= 0) return;
    if (dirty_n >= GFX_DIRTY_MAX) { dirty_all = 1; return; }
    dirty_r[dirty_n].x = x;
    dirty_r[dirty_n].y = y;
    dirty_r[dirty_n].w = w;
    dirty_r[dirty_n].h = h;
    dirty_n++;
}

/* copy one dirty rectangle from the back buffer to video memory */
static void blit_rect(int lx, int ly, int lw, int lh) {
    int sx = lx * gscale, sy = ly * gscale;
    int sw = lw * gscale, sh = lh * gscale;
    /* The screen, not the current draw target: gfx_flush() may run while a
     * guest buffer (8bpp) is still the active target. */
    int bytes = screen_bpp / 8;
    for (int r = 0; r < sh; r++) {
        uint8_t *d = fb + (uint32_t)(sy + r) * (uint32_t)pitch + (uint32_t)sx * (uint32_t)bytes;
        const uint8_t *s = back + (uint32_t)(sy + r) * (uint32_t)back_pitch + (uint32_t)sx * (uint32_t)bytes;
        for (int i = 0; i < sw * bytes; i++) d[i] = s[i];
    }
}

void gfx_flush(void) {
    if (pd_valid) {
        if (dirty_n < GFX_DIRTY_MAX) {
            dirty_r[dirty_n].x = pd_x0;
            dirty_r[dirty_n].y = pd_y0;
            dirty_r[dirty_n].w = pd_x1 - pd_x0 + 1;
            dirty_r[dirty_n].h = pd_y1 - pd_y0 + 1;
            dirty_n++;
        } else {
            dirty_all = 1;
        }
        pd_valid = 0;
    }
    if (!gfx_on || !back) { dirty_n = 0; dirty_all = 0; return; }
    if (dirty_all) {
        blit_rect(0, 0, GFX_W, GFX_H);
    } else {
        for (int i = 0; i < dirty_n; i++)
            blit_rect(dirty_r[i].x, dirty_r[i].y, dirty_r[i].w, dirty_r[i].h);
    }
    dirty_n = 0;
    dirty_all = 0;
}

void gfx_flush_all(void) {
    dirty_all = 1;
    gfx_flush();
}

/* Pixel size of the active mode: 1 for a 320x200 target (plain VGA mode
 * 13h or SVGA 320x200), 2 when the SVGA device only accepts 640x400 and we
 * render the 320x200 UI into it doubled.  All primitives work in logical
 * 320x200 coordinates and expand by this factor. */
/* ---- temporary COM1 tracing (debug) --------------------------------
 * Dumps the live VGA register file so QEMU and VMware runs can be
 * compared register by register.  COM1 was initialised by net_init()
 * before the shell (and therefore before any gfx call).  The poll is
 * bounded: a machine without a serial port must not hang here. */
#define GFX_TRACE 1
#if GFX_TRACE
static void tr_c(char c) {
    for (int i = 0; i < 100000; i++)
        if (inb(0x3F8 + 5) & 0x20) break;
    outb(0x3F8, (uint8_t)c);
}
static void tr_s(const char *s) { while (*s) tr_c(*s++); }
static void tr_h2(uint8_t v) {
    const char *d = "0123456789ABCDEF";
    tr_c(d[(v >> 4) & 0xF]); tr_c(d[v & 0xF]);
}
static void tr_h32(uint32_t v) {
    tr_h2((uint8_t)(v >> 24)); tr_h2((uint8_t)(v >> 16));
    tr_h2((uint8_t)(v >> 8));  tr_h2((uint8_t)v);
}
static void gfx_trace(const char *tag) {
    tr_s("[gfx] "); tr_s(tag);
    tr_s(" MIS="); tr_h2(inb(0x3CC));
    tr_s(" SR=");
    for (int i = 0; i < 5; i++) { outb(0x3C4, (uint8_t)i); tr_h2(inb(0x3C5)); tr_c(' '); }
    tr_s("CR=");
    outb(0x3D4, 0x11); outb(0x3D5, (uint8_t)(inb(0x3D5) & 0x7F));
    for (int i = 0; i < 25; i++) { outb(0x3D4, (uint8_t)i); tr_h2(inb(0x3D5)); tr_c(' '); }
    tr_s("GC=");
    for (int i = 0; i < 9; i++) { outb(0x3CE, (uint8_t)i); tr_h2(inb(0x3CF)); tr_c(' '); }
    tr_s("AR=");
    for (int i = 0x10; i < 0x15; i++) { inb(0x3DA); outb(0x3C0, (uint8_t)i); tr_h2(inb(0x3C1)); tr_c(' '); }
    inb(0x3DA); outb(0x3C0, 0x20);   /* restore PAS: video on */
    tr_s("\n");
}
#else
static void gfx_trace(const char *tag) { (void)tag; }
#endif

/* EGA-style 16 colors for DAC entries 0..15; each channel is a 6-bit value
 * (0..63).  Order matches the enum in gfx.h. */
static const uint8_t pal16[16][3] = {
    {  0,  0,  0 },   /* black          */
    {  0,  0, 42 },   /* blue           */
    {  0, 42,  0 },   /* green          */
    {  0, 42, 42 },   /* cyan           */
    { 42,  0,  0 },   /* red            */
    { 42,  0, 42 },   /* magenta        */
    { 42, 21,  0 },   /* brown          */
    { 42, 42, 42 },   /* grey           */
    { 21, 21, 21 },   /* dark grey      */
    {  0,  0, 63 },   /* light blue     */
    {  0, 63,  0 },   /* light green    */
    {  0, 63, 63 },   /* light cyan     */
    { 63,  0,  0 },   /* light red      */
    { 63,  0, 63 },   /* light magenta  */
    { 63, 63,  0 },   /* yellow         */
    { 63, 63, 63 },   /* white          */
};

extern const uint8_t gfx_font8[95][8];
extern const uint8_t gfx_font_ui[95][12];   /* 8x12 high-res UI face (N/UI) */

uint8_t *gfx_fb(void) { return (uint8_t *)fb; }
int      gfx_pitch(void) { return pitch; }
int gfx_active(void) { return gfx_on; }

/* ---- VGA register programming ------------------------------------- */

static void seq_wr(uint8_t idx, uint8_t val) {
    outb(0x3C4, idx); outb(0x3C5, val);
}
static void crtc_wr(uint8_t idx, uint8_t val) {
    outb(0x3D4, idx); outb(0x3D5, val);
}
static void gc_wr(uint8_t idx, uint8_t val) {
    outb(0x3CE, idx); outb(0x3CF, val);
}
static void ac_wr(uint8_t idx, uint8_t val) {
    inb(0x3DA);                       /* reset the AC address flip-flop */
    outb(0x3C0, idx); outb(0x3C0, val);   /* index then data, both at 3C0 */
}

static void load_dac_palette(void) {
    /* Write the 8-bit equivalents (v * 255 / 63) rather than the raw 6-bit
     * values: the VGA DAC keeps only the low 6 bits, so 170 still lands as
     * 42 there, while VMware's SVGA 8bpp path reads the same register file
     * as 8-bit components -- feeding it 6-bit numbers renders the whole
     * palette at a quarter brightness.  One table, both paths correct. */
    outb(0x3C8, 0);                   /* DAC palette write index 0 */
    for (int i = 0; i < 16; i++) {
        outb(0x3C9, (uint8_t)(pal16[i][0] * 255u / 63u));
        outb(0x3C9, (uint8_t)(pal16[i][1] * 255u / 63u));
        outb(0x3C9, (uint8_t)(pal16[i][2] * 255u / 63u));
    }
}

/* ---- VMware SVGA ---------------------------------------------------
 * VMware's SVGA-II device is what actually drives the display on a VMware
 * guest, and it derives the screen size from its own registers -- not from
 * the VGA CRTC.  Programming mode 13h through the CRTC alone therefore
 * leaves the guest either on the old text console or on a resolution the
 * device guessed from the timings (720x400 / 640x480), with the pixel
 * data smeared across it.
 *
 * The reliable, BIOS-free path is the device's own 8bpp linear
 * framebuffer: set width/height/depth, enable, then draw at
 * FB_START + FB_OFFSET with the pitch the device reports.  The VGA
 * register path stays as the fallback for machines without SVGA.
 *
 * The register file is the device's I/O BAR: index at +0, value at +1
 * (this is what the Linux vmwgfx driver uses).  Locate it through PCI
 * instead of assuming a port number -- VMware's BIOS picks one (0x1070
 * on a stock Workstation box), QEMU another. */
#define SVGA_PCI_VENDOR   0x15ADu
#define SVGA_PCI_DEVICE   0x0405u        /* SVGA-II */
#define SVGA_PCI_DEVICE2  0x0710u        /* SVGA (older) */

#define SVGA_REG_ID              0
#define SVGA_REG_ENABLE          1
#define SVGA_REG_WIDTH           2
#define SVGA_REG_HEIGHT          3
#define SVGA_REG_MAX_WIDTH       4
#define SVGA_REG_MAX_HEIGHT      5
#define SVGA_REG_DEPTH           6
#define SVGA_REG_BITS_PER_PIXEL  7
#define SVGA_REG_PSEUDOCOLOR     8
#define SVGA_REG_RED_MASK        9
#define SVGA_REG_GREEN_MASK      10
#define SVGA_REG_BLUE_MASK       11
#define SVGA_REG_BYTES_PER_LINE  12
#define SVGA_ID_2                0x90000002u
#define SVGA_REG_FB_START        13
#define SVGA_REG_FB_OFFSET       14
#define SVGA_REG_VRAM_SIZE       15
#define SVGA_PALETTE_BASE        1024     /* 256 colours * 3 bytes */

static uint16_t svga_io = 0;             /* index port of the I/O BAR */

/* Truecolour support.  8 = palette mode (VGA/SVGA 8bpp), 32 = BGRX linear
 * framebuffer.  32bpp is what makes alpha blending possible: with 16
 * palette entries a translucent surface would have to share one of 16
 * colours with whatever is behind it, which is exactly the effect the
 * glass look needs to avoid. */
int gfx_w = 320, gfx_h = 240;
static uint32_t pal32[16];

static void build_pal32(void) {
    /* Aero-ish 16-colour table (A5).  The old EGA palette was what made
     * every UI element look Win95; the indices stay the same so all the
     * uint8_t APIs keep working. */
    static const uint32_t pal_rgb[16] = {
        0x000000, 0x1E3A8A, 0x0B6E4F, 0x0E7490,
        0xB91C1C, 0x7E22CE, 0x92400E, 0x9CA3AF,
        0x4B5563, 0x60A5FA, 0x34D399, 0x67E8F9,
        0xF87171, 0xD8B4FE, 0xFDE68A, 0xFFFFFF,
    };
    for (int i = 0; i < 16; i++) pal32[i] = pal_rgb[i];
}
static uint32_t svga_fb_bar = 0;         /* framebuffer BAR (physical) */
static int      svga_present = -1;       /* -1 unknown, 0 no, 1 yes */
static int      svga_active = 0;         /* 1 while we own the SVGA mode */

static uint32_t svga_rd(uint32_t reg) {
    outl(svga_io, reg);
    return inl(svga_io + 1);
}
static void svga_wr(uint32_t reg, uint32_t val) {
    outl(svga_io, reg);
    outl(svga_io + 1, val);
}

static uint32_t pci_cfg32(uint8_t dev, uint8_t fn, uint8_t off) {
    outl(0xCF8, 0x80000000u | ((uint32_t)dev << 11) |
                ((uint32_t)fn << 8) | (off & 0xFCu));
    return inl(0xCFC);
}

static void pci_cfg32w(uint8_t dev, uint8_t fn, uint8_t off, uint32_t v) {
    outl(0xCF8, 0x80000000u | ((uint32_t)dev << 11) |
                ((uint32_t)fn << 8) | (off & 0xFCu));
    outl(0xCFC, v);
}

/* 1 when an SVGA device was found and svga_io / svga_fb_bar are valid */
/* ---- Bochs VBE (the QEMU "-vga std" device) -------------------------
 * Two ports: 0x1CE selects a register, 0x1CF reads/writes it.  Unlike the
 * VMware SVGA device there is no ID handshake or config ring to set up:
 * write XRES/YRES/BPP, flip the enable bit and the card starts scanning
 * out the linear framebuffer.  This is the reliable path to 32bpp. */
#define VBE_INDEX   0x1CE
#define VBE_DATA    0x1CF
#define VBE_REG_ID  0
#define VBE_XRES    1
#define VBE_YRES    2
#define VBE_BPP     3
#define VBE_ENABLE  4
#define VBE_VIRT_W  6
#define VBE_VIRT_H  7

static uint16_t vbe_read(uint16_t idx) {
    outw(VBE_INDEX, idx);
    return inw(VBE_DATA);
}
static void vbe_write(uint16_t idx, uint16_t v) {
    outw(VBE_INDEX, idx);
    outw(VBE_DATA, v);
}

static int vbe_present(void) {
    uint16_t id = vbe_read(VBE_REG_ID);
    return (id & 0xFFF0u) == 0xB0C0u || (id & 0xFFF0u) == 0xB5C0u;
}

static uint32_t gfx_vga_bar;

static uint32_t vbe_lfb(void) {
    /* QEMU/Bochs VGA: vendor 1234h device 1111h, BAR0 = framebuffer */
    for (int dev = 0; dev < 32; dev++)
        for (int fn = 0; fn < 8; fn++) {
            uint32_t id = pci_cfg32((uint8_t)dev, (uint8_t)fn, 0);
            if ((id & 0xFFFFu) == 0x1234u && (id >> 16) == 0x1111u) {
                /* Memory space must be enabled or every write to the BAR
                 * is silently dropped -- the mode set succeeds, the screen
                 * stays black. */
                uint32_t cmd = pci_cfg32((uint8_t)dev, (uint8_t)fn, 0x04);
                if (!(cmd & 0x2u))
                    pci_cfg32w((uint8_t)dev, (uint8_t)fn, 0x04, cmd | 0x2u);
                uint32_t bar = pci_cfg32((uint8_t)dev, (uint8_t)fn, 0x10) & 0xFFFFFFF0u;
                if (bar) return bar;
            }
        }
    return 0xE0000000u;
}

static int vbe_enter(int w, int h, int bpp) {
    if (!vbe_present()) return 0;
    vbe_write(VBE_ENABLE, 0);
    vbe_write(VBE_XRES, (uint16_t)w);
    vbe_write(VBE_YRES, (uint16_t)h);
    vbe_write(VBE_BPP, (uint16_t)bpp);
    vbe_write(VBE_VIRT_W, (uint16_t)w);
    vbe_write(VBE_VIRT_H, (uint16_t)h);
    vbe_write(VBE_ENABLE, 0x41);        /* enable | linear framebuffer */
    if (vbe_read(VBE_XRES) != (uint16_t)w) {
        gfx_trace("vbe: xres refused");
        return 0;
    }
    if (vbe_read(VBE_BPP) != (uint16_t)bpp) {
        gfx_trace("vbe: bpp refused");
        return 0;
    }

    uint32_t lfb = vbe_lfb();
    uint32_t span = (uint32_t)w * (uint32_t)h * (uint32_t)(bpp / 8);
    if (!span) return 0;
    span = (span + 4095u) & ~4095u;
    if (paging_enabled() && paging_map_mmio(lfb, span) != 0) {
        gfx_trace("vbe: cannot map the framebuffer");
        return 0;
    }

    fb = (uint8_t *)lfb;
    pitch = w * (bpp / 8);
    svga_active = 1;                    /* we own a linear framebuffer */

    return 1;
}

static int svga_probe(void) {
    if (svga_present >= 0) return svga_present;
    svga_present = 0;
    for (int dev = 0; dev < 32 && !svga_present; dev++) {
        for (int fn = 0; fn < 8 && !svga_present; fn++) {
            uint32_t id = pci_cfg32((uint8_t)dev, (uint8_t)fn, 0);
            uint16_t vendor = (uint16_t)(id & 0xFFFFu);
            uint16_t device = (uint16_t)(id >> 16);
            if (vendor != SVGA_PCI_VENDOR) continue;
            if (device != SVGA_PCI_DEVICE && device != SVGA_PCI_DEVICE2) continue;

            uint32_t bar0 = pci_cfg32((uint8_t)dev, (uint8_t)fn, 0x10);
            uint32_t bar1 = pci_cfg32((uint8_t)dev, (uint8_t)fn, 0x14);
            if (!(bar0 & 1u)) continue;              /* want the I/O BAR */
            uint16_t base = (uint16_t)(bar0 & 0xFFFCu);
            if (!base) continue;

            outl(base, SVGA_REG_ID);
            uint32_t svga_id = inl(base + 1);
            if ((svga_id & 0xFFFFF000u) != 0x90000000u) continue;

            svga_io = base;
            svga_fb_bar = bar1 & 0xFFFFFFF0u;
            /* Negotiate the SVGA-II register set.  Without writing ID_2 the
             * device stays in the legacy register set where BITS_PER_PIXEL,
             * DEPTH and the RGB masks are not defined -- on real VMware that
             * made 640x480x32 programming read back as 8bpp/refused. */
            svga_wr(SVGA_REG_ID, SVGA_ID_2);
            svga_present = 1;
            gfx_trace("svga found id2");
        }
    }
    if (!svga_present) gfx_trace("no svga");
    return svga_present;
}

/* Put the device into a w*h*8bpp linear-framebuffer mode.  Returns 1 on
 * success and leaves fb/pitch pointing at the device framebuffer. */
static int svga_enter(int w, int h, int bpp) {
    if (!svga_probe() || !svga_fb_bar) return 0;

    /* The BAR lives in PCI MMIO space, well above the RAM the kernel
     * identity-maps at boot.  Without an explicit mapping every write to
     * the framebuffer raises #PF, which looks exactly like a black screen
     * (the mode switch succeeded, so the text console is gone as well). */
    svga_wr(SVGA_REG_ENABLE, 0);                 /* reprogram while idle */
    /* In SVGA-II the memory pixel format is BITS_PER_PIXEL=32 while the
     * colour depth is 24 (RGB888 in a 32-bit word).  Some VMware builds
     * refuse DEPTH=32 while accepting 24. */
    uint32_t depth = (bpp == 32) ? 24u : (uint32_t)bpp;
    svga_wr(SVGA_REG_WIDTH, (uint32_t)w);
    svga_wr(SVGA_REG_HEIGHT, (uint32_t)h);
    svga_wr(SVGA_REG_DEPTH, depth);
    svga_wr(SVGA_REG_BITS_PER_PIXEL, (uint32_t)bpp);
    if (bpp == 32) {
        svga_wr(SVGA_REG_PSEUDOCOLOR, 0);
        svga_wr(SVGA_REG_RED_MASK,   0x00FF0000u);
        svga_wr(SVGA_REG_GREEN_MASK, 0x0000FF00u);
        svga_wr(SVGA_REG_BLUE_MASK,  0x000000FFu);
    }

    if (svga_rd(SVGA_REG_BITS_PER_PIXEL) != (uint32_t)bpp) {
        gfx_trace(bpp == 32 ? "svga: 32bpp refused" : "svga: 8bpp refused");
        return 0;
    }
    uint32_t bpl = svga_rd(SVGA_REG_BYTES_PER_LINE);
    if (!bpl || bpl > 8192u) {
        gfx_trace("svga: bad pitch");
        return 0;
    }

    /* Map only the framebuffer range this mode actually uses: the VMware
     * VRAM BAR can be 256 MiB and mapping all of it is wasteful (and some
     * firmware leaves VRAM_SIZE larger than the PTE range available). */
    uint32_t off = svga_rd(SVGA_REG_FB_OFFSET);
    uint32_t need = off + bpl * (uint32_t)h;
    if (need < off) need = 4096u;
    need = (need + 4095u) & ~4095u;
    if (need < 4096u) need = 4096u;
    if (paging_enabled() && paging_map_mmio(svga_fb_bar, need) != 0) {
        gfx_trace("svga: cannot map the framebuffer BAR");
        return 0;
    }

    svga_wr(SVGA_REG_ENABLE, 1);

    /* A device may accept the register writes and still refuse the mode
     * (some revisions clamp to their minimum geometry).  Trust only what
     * it reports back once enabled -- otherwise we would draw into VRAM
     * that is never scanned out, i.e. a black screen. */
    if (svga_rd(SVGA_REG_WIDTH) != (uint32_t)w ||
        svga_rd(SVGA_REG_HEIGHT) != (uint32_t)h) {
        svga_wr(SVGA_REG_ENABLE, 0);
        gfx_trace("svga: geometry refused");
        return 0;
    }

    uint8_t *linear = (uint8_t *)(svga_fb_bar + off);

    /* the mapping must really be there before we hand it to the UI */
    volatile uint8_t *probe = linear;
    uint8_t keep = probe[0];
    probe[0] = 0xA5;
    int ok = (probe[0] == 0xA5);
    probe[0] = keep;
    if (!ok) {
        svga_wr(SVGA_REG_ENABLE, 0);
        gfx_trace("svga: fb not writable");
        return 0;
    }

    fb = linear;
    pitch = (int)bpl;
    svga_active = 1;

    /* Palette: VMware serves 8bpp from the VGA DAC but reads its entries
     * as full 8-bit components, so load_dac_palette() writes the 8-bit
     * form of each EGA colour.  Program the device's own palette
     * registers as well -- versions that prefer them then agree. */
    for (int i = 0; i < 16; i++) {
        svga_wr(SVGA_PALETTE_BASE + i * 3 + 0, (uint32_t)pal16[i][0] * 255u / 63u);
        svga_wr(SVGA_PALETTE_BASE + i * 3 + 1, (uint32_t)pal16[i][1] * 255u / 63u);
        svga_wr(SVGA_PALETTE_BASE + i * 3 + 2, (uint32_t)pal16[i][2] * 255u / 63u);
    }
    return 1;
}

/* give the display back to the VGA core (text console) */
static void svga_disable(void) {
    if (!svga_active) return;
    svga_wr(SVGA_REG_ENABLE, 0);
    svga_active = 0;
}

/* ---- mode 13h ----------------------------------------------------- */

static void gfx_program_mode13h(void);

/* ---- BIOS text-mode snapshot --------------------------------------
 * The kernel boots in the BIOS-provided 80x25 text console.  Before we
 * reprogram anything we read back the live sequencer / CRTC / GC / AC
 * state and replay it verbatim on exit, so the shell console returns to the
 * exact register configuration QEMU's BIOS gave us (a hand-written text
 * table mismatches the plane decode and leaves 0xB8000 blank). */

static uint8_t snap_seq[5];
static uint8_t snap_crtc[25];
static uint8_t snap_gc[9];
static uint8_t snap_ac[20];          /* AC palette 0x00..0x0F + control 0x10..0x13 */
static uint8_t snap_dac[768];        /* full 256-entry DAC palette */
static uint8_t snap_misc;
static int snap_done = 0;

/* The 8x16 text font lives in VGA plane 2 at 0xA0000.  Mode 13h writes to
 * the framebuffer through chain-4 addressing, which reaches all four planes
 * and therefore destroys that font; without a copy the console turns into
 * garbage (or a screen full of repeated glyphs) after leaving the desktop. */
static uint8_t font_snap[16384];
static int font_saved = 0;
static uint16_t text_snap[80 * 25];      /* char + attribute of the console */
static volatile uint16_t *const textbuf = (volatile uint16_t *)0xB8000;

/* Reading the font plane needs the same memory layout the write path uses:
 * odd/even addressing off (SR4), plane 2 selected (SR2 map mask + GR4 read
 * map), sequential addressing and the 0xA0000 window.  Saving without that
 * would copy the interleaved char/attribute view instead of the glyphs. */
static void font_regs_before(void) {
    seq_wr(0x02, 0x04);              /* map mask: plane 2 only */
    seq_wr(0x04, 0x06);              /* odd/even off, sequential */
    gc_wr(0x04, 0x02);               /* read map select = plane 2 */
    gc_wr(0x05, 0x00);
    gc_wr(0x06, 0x04);               /* A0000..AFFFF */
}

static void font_regs_after(void) {
    seq_wr(0x02, snap_seq[2]);
    seq_wr(0x04, snap_seq[4]);
    gc_wr(0x04, snap_gc[4]);
    gc_wr(0x05, snap_gc[5]);
    gc_wr(0x06, snap_gc[6]);
}

static void save_font(void) {
    font_regs_before();
    for (int i = 0; i < 16384; i++) font_snap[i] = vga_fb[i];
    font_regs_after();
    font_saved = 1;
}

static void restore_font(void) {
    font_regs_before();
    for (int i = 0; i < 16384; i++) vga_fb[i] = font_snap[i];
    font_regs_after();
}

static void save_text_state(void) {
    /* 0xB8000 is the 0x8000 offset of text planes 0/1 inside the 256 KiB
     * VRAM, so the mode 13h framebuffer overwrites the console cells:
     * keep a copy of them (80x25 char/attribute words) on every entry,
     * the register snapshot only needs to be taken once. */
    for (int i = 0; i < 80 * 25; i++) text_snap[i] = textbuf[i];

    if (snap_done) return;
    for (int i = 0; i < 5; i++) {
        outb(0x3C4, (uint8_t)i); snap_seq[i] = inb(0x3C5);
    }
    /* unlock CR11 so CR0..CR7 can actually be read back */
    outb(0x3D4, 0x11);
    outb(0x3D5, (uint8_t)(inb(0x3D5) & 0x7F));
    for (int i = 0; i < 25; i++) {
        outb(0x3D4, (uint8_t)i); snap_crtc[i] = inb(0x3D5);
    }
    for (int i = 0; i < 9; i++) {
        outb(0x3CE, (uint8_t)i); snap_gc[i] = inb(0x3CF);
    }
    /* AC: palette 0x00..0x0F and the control registers 0x10..0x13 */
    for (int i = 0; i < 20; i++) {
        inb(0x3DA);
        outb(0x3C0, (uint8_t)i);
        snap_ac[i] = inb(0x3C1);
    }
    inb(0x3DA);                      /* leave the flip-flop in a known state */
    /* DAC: all 256 entries, so text-mode colours come back exactly */
    outb(0x3C7, 0);
    for (int i = 0; i < 768; i++) snap_dac[i] = inb(0x3C9);
    snap_misc = inb(0x3CC);
    save_font();                     /* keep a copy of the text font */
    snap_done = 1;
}

/* ---- runtime font taken from the VGA text plane -----------------------
 * The built-in gfx_font8 table is a Consolas-9px downsample: at 8x8 the
 * small letters collapse into blobs, which is what made the CDE desktop
 * text look garbled.  The VGA card keeps a real, crisp bitmap font in
 * plane 2 for the text console and save_font() already copies it, so draw
 * with that font (8 wide x 16 tall) whenever it is available.  CDE centres
 * its text with gfx_text_height(), so it stays correct either way. */
static uint8_t rt_font[95][16];
static int     rt_font_ok = 0;

/* Compact 8x12 UI font.  A VGA 8x16 glyph only has ink in rows 2..13;
 * rows 0,1 and 14,15 are blank.  Cropping them keeps EVERY stroke intact
 * while shrinking the cell by 25%.  Downsampling (OR-ing neighbouring rows
 * or sampling every other line) was tried here before and turned 'e' into
 * 'o' / 'V' into 'U' -- never do that.  Glyph width is still 8 px. */
/* UI text height.  The old 8x8 was made by OR-ing rows of the VGA 8x16
 * glyph (4+5, 7+8, 12+13+14), which squeezed strokes together and made
 * letters look warped.  Cropping 10 consecutive rows (3..12) keeps every
 * stroke exactly as the VGA font drew it -- no merging, no distortion --
 * while still fitting 20 rows on a 320x200 screen.  A TTF font, when one
 * is configured in /etc/font.cfg, replaces this table entirely. */
#define UI_FONT_H 10
static uint8_t ui_font[95][UI_FONT_H];
static int     ui_font_ok = 0;

/* Row offset into rt_font for the built-in cropped face. */
#define UI_GLYPH_TOP 3

static void build_ui_font(void) {
    for (int g = 0; g < 95; g++)
        for (int r = 0; r < UI_FONT_H; r++)
            ui_font[g][r] = rt_font_ok ? rt_font[g][UI_GLYPH_TOP + r]
                                       : (r < 8 ? gfx_font8[g][r] : 0);
    ui_font_ok = 1;
    /* /etc/font.cfg can point at a .ttf; on any failure keep the above. */
    if (ttf_apply(ui_font, UI_FONT_H, 8))
        klog_add("FONT", ttf_status());
}

static uint8_t rev8(uint8_t b) {
    b = (uint8_t)((b >> 4) | (b << 4));
    b = (uint8_t)(((b & 0xCC) >> 2) | ((b & 0x33) << 2));
    b = (uint8_t)(((b & 0xAA) >> 1) | ((b & 0x55) << 1));
    return b;
}

/* Must run while the text-mode font is still live in plane 2. */
static void build_runtime_font(void) {
    if (!font_saved) return;

    /* glyph height comes from CRTC max-scan-line; in plane 2 every
     * character occupies a fixed 32-byte slot */
    outb(0x3D4, 0x09);
    uint8_t cr9 = inb(0x3D5);
    int height = (cr9 >= 7 && cr9 <= 31) ? (int)cr9 + 1 : 16;
    if (height < 12) return;                 /* 8x8 console: keep the table */

    int ink = 0;
    for (int g = 0; g < 95; g++) {
        const uint8_t *src = &font_snap[(uint32_t)(g + 32) * 32u];
        for (int r = 0; r < 16; r++) {
            int s = (height == 16) ? r : (r * height / 16);
            uint8_t v = (s < 32) ? rev8(src[s]) : 0;   /* MSB = leftmost */
            rt_font[g][r] = v;
            if (v) ink++;
        }
    }
    /* a real font has ink in most glyphs; an empty plane 2 means the BIOS
     * did not leave its font where we read it from */
    rt_font_ok = (ink > 600);

}

int gfx_text_height(void) { return GFX_GLYPH_H; }

int gfx_enter_mode13h(void) {
    gfx_trace("pre");
    save_text_state();
    build_runtime_font();             /* VGA 8x16 glyphs */
    build_ui_font();                  /* cropped 8x12 UI glyphs */
    gfx_trace("font=ui");

    fb = vga_fb;
    pitch = GFX_W;
    gscale = 1;
    gmode = 0;

    /* Mode ladder, most capable first.  Each step is verified before it is
     * accepted: an SVGA device that silently ignores WIDTH/HEIGHT leaves a
     * black screen, and a VGA that does not latch graphics mode leaves the
     * framebuffer invisible -- both used to look like "the desktop hangs".
     *
     *  1. SVGA 320x200x8   (VMware; 1:1, what the UI is designed for)
     *  2. SVGA 640x400x8   (devices that only accept 640-wide modes: the
     *                       same UI drawn at 2x, so nothing is lost)
     *  3. VGA mode 13h     (plain VGA / QEMU)
     *  4. nothing          (restore the text console and report) */
    build_pal32();
    if (vbe_enter(GFX_W * 2, GFX_H * 2, 32)) {
        screen_bpp = 32; gscale = 2; gmode = 1;
        gfx_trace("mode=vbe 32bpp linear 2x");
    } else if (vbe_enter(GFX_W * 2, GFX_H * 2, 8)) {
        screen_bpp = 8; gscale = 2; gmode = 1;
        gfx_trace("mode=vbe 8bpp linear 2x");
    } else if (vbe_enter(GFX_W, GFX_H, 32)) {
        screen_bpp = 32; gscale = 1; gmode = 1;
        gfx_trace("mode=vbe 32bpp linear 1x");
    } else if (vbe_enter(GFX_W, GFX_H, 8)) {
        screen_bpp = 8; gscale = 1; gmode = 1;
        gfx_trace("mode=vbe 8bpp linear 1x");
    } else if (svga_enter(GFX_W * 2, GFX_H * 2, 32)) {
        /* Real VMware SVGA II scans out 32bpp; QEMU has a VBE compatibility layer
         * so it never reaches this branch.  svga_enter verifies
         * BITS_PER_PIXEL, geometry, FB_OFFSET and that the LFB is
         * writable, and bails to the 8bpp branch below on refusal. */
        screen_bpp = 32; gscale = 2; gmode = 2;
        gfx_trace("mode=svga 32bpp linear 2x");
    } else if (svga_enter(GFX_W * 2, GFX_H * 2, 8)) {
        screen_bpp = 8; gscale = 2; gmode = 2;
        gfx_trace("mode=svga 8bpp linear 2x");
    
    } else {
        /* Fallback: plain VGA mode 13h through the CRTC.  No real-mode
         * BIOS hop -- the register table below is the whole mode set. */
        gfx_program_mode13h();
        gfx_trace("post-modeset");

        /* verify: AC10 bit0 = graphics mode, AC10 bit6 = 256-color */
        (void)inb(0x3DA);
        outb(0x3C0, 0x10);
        uint8_t ar10 = inb(0x3C1);
        (void)inb(0x3DA);
        outb(0x3C0, 0x20);            /* restore PAS: video on */
        if (!(ar10 & 0x01)) {
            gfx_trace("mode13 FAILED (AC10 bit0 clear)");
            gfx_on = 0;
            gfx_restore_text();
            return 0;
        }
        screen_bpp = 8;
        gscale = 1;
        gmode = 1;
    }

    load_dac_palette();

    /* off-screen buffer for double buffering.  On a machine too small to
     * hold it the primitives transparently fall back to writing video RAM
     * directly (set_screen_target picks fb); gfx_flush() then does nothing. */
    /* screen_bpp, not fb_bpp: fb_bpp still holds the *previous* target's
     * format here, so a 32bpp mode would get an 8bpp-sized buffer and every
     * row would overrun into the next one. */
    back_pitch = GFX_W * gscale * (screen_bpp / 8);
    back = (uint8_t *)kmalloc((uint32_t)back_pitch * (GFX_H * gscale));
    if (back) {
        uint32_t n = (uint32_t)back_pitch * (uint32_t)(GFX_H * gscale);
        for (uint32_t i = 0; i < n; i++) back[i] = 0;
    }
    base_tgt = 0;                 /* a new mode invalidates any base target */
    set_screen_target();

    gfx_on = 1;
    gfx_trace(back ? "post (double buffered)" : "post (direct)");
    gfx_clear(GFX_BLACK);
    gfx_flush_all();
    return 1;
}

int gfx_mode(void)      { return gmode; }
int gfx_scale(void)     { return gscale; }
int gfx_bpp(void)       { return screen_bpp; }
int gfx_width(void)     { return GFX_W * gscale; }
int gfx_height(void)    { return GFX_H * gscale; }
const char *gfx_mode_name(void) {
    if (gmode == 2)
        return gscale == 2 ? (screen_bpp == 32 ? "svga 640x480x32 (2x)"
                                               : "svga 640x480x8 (2x)")
                           : (screen_bpp == 32 ? "svga 320x240x32" : "svga 320x240x8");
    if (gmode == 1)
        return gscale == 2 ? (screen_bpp == 32 ? "vbe 640x480x32 (2x)"
                                               : "vbe 640x480x8 (2x)")
                           : "vbe 320x240";
    return "text";
}

int gfx_set_scale(int scale) {
    if (!gfx_on || (scale != 1 && scale != 2)) return -1;
    if (scale == gscale) return 0;
    /* Only the SVGA path can change geometry.  Mode 13h is hard-wired to
     * 320x200 by the CRTC table; trying to reprogram it live broke the
     * display on real VGA, so refuse instead of leaving a black screen. */
    if (!svga_active) return -1;
    if (!svga_enter(GFX_W * scale, GFX_H * scale, screen_bpp)) return -1;
    gscale = scale;
    if (back) kfree(back);
    back_pitch = GFX_W * gscale * (screen_bpp / 8);
    back = (uint8_t *)kmalloc((uint32_t)back_pitch * (GFX_H * gscale));
    base_tgt = 0;
    set_screen_target();
    gfx_clear(GFX_BLACK);
    gfx_flush_all();
    return 0;
}

/* Canonical mode 13h register set (320x200x256, chain-4, linear
 * 0xA0000..0xAFFFF).  Values follow the IBM VGA BIOS mode table. */
static void gfx_program_mode13h(void) {
    /* 1. turn video output off while we reprogram the whole controller */
    (void)inb(0x3DA);                 /* reset AC flip-flop */
    outb(0x3C0, 0x00);                /* index 0, PAS=0: video disabled */

    /* 2. misc output: 25MHz dot clock, colour, 0xA0000..0xBFFFF RAM map */
    outb(0x3C2, 0x63);

    /* 3. sequencer: hold reset, program, release */
    seq_wr(0x00, 0x01);              /* asynchronous reset asserted */
    seq_wr(0x01, 0x01);              /* 8-dot clock, screen on */
    seq_wr(0x02, 0x0F);              /* write plane mask: all four planes */
    seq_wr(0x03, 0x00);              /* character map select */
    seq_wr(0x04, 0x0E);              /* extended memory, odd/even off, chain 4 */
    seq_wr(0x00, 0x03);              /* release both resets (as the BIOS does) */

    /* 4. CRTC: unlock CR11 bit 7, load the full mode-13h timing set
     *    (CR00..CR18), then re-lock.  The table must be complete: an
     *    earlier version of this table was missing four zeros plus the
     *    0x9C/0x0E/0x8F triple, so every value after CR0x0C landed on the
     *    wrong register.  CR0x0D (start address low) became 0x28, which
     *    shifted the whole picture 160 pixels to the right with wrap-around,
     *    and CR0x12 (vertical display end) became 0xFF, which made the
     *    scanout 512 lines tall.  The desktop looked sheared in QEMU and on
     *    any adapter that trusts the CRTC. */
    static const uint8_t crtc13[25] = {
        0x5F, 0x4F, 0x50, 0x82, 0x54, 0x80, 0xBF, 0x1F,   /* CR0x00 - 0x07 */
        0x00, 0x41, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,   /* CR0x08 - 0x0F */
        0x9C, 0x0E, 0x8F, 0x28, 0x40, 0x96, 0xB9, 0xA3,   /* CR0x10 - 0x17 */
        0xFF                                              /* CR0x18        */
    };
    crtc_wr(0x11, 0x00);             /* unlock CR0..CR7 */
    for (int i = 0; i < 25; i++)
        if (i != 0x11) crtc_wr((uint8_t)i, crtc13[i]);
    crtc_wr(0x11, 0x8E);             /* vertical retrace end + protect */

    /* 5. graphics controller: chain-4, 256-colour shift, 0xA0000 window */
    gc_wr(0x00, 0x00);
    gc_wr(0x01, 0x00);
    gc_wr(0x02, 0x00);
    gc_wr(0x03, 0x00);
    gc_wr(0x04, 0x00);               /* read map select 0 */
    gc_wr(0x05, 0x40);               /* shift 256: 256-colour addressing */
    gc_wr(0x06, 0x05);               /* memory map: 0xA0000, chain-4 off */
    gc_wr(0x07, 0x0F);               /* colour don't-care */
    gc_wr(0x08, 0xFF);               /* bit mask: all bits writeable */

    /* 6. attribute controller: palette 0..15 then the mode registers */
    (void)inb(0x3DA);                 /* reset AC flip-flop */
    for (int i = 0; i < 16; i++) {
        outb(0x3C0, (uint8_t)i);      /* index 0x00..0x0F */
        outb(0x3C0, (uint8_t)i);      /* data: colours map 1:1 */
    }
    ac_wr(0x10, 0x41);               /* graphics mode + 256-colour (bit 6) */
    ac_wr(0x11, 0x00);               /* blink disabled, no line compare */
    ac_wr(0x12, 0x0F);               /* all four colour planes enabled */
    ac_wr(0x13, 0x00);               /* horizontal pan = 0 */
    ac_wr(0x14, 0x00);               /* colour select = 0 */

    /* 7. re-enable video output */
    (void)inb(0x3DA);
    outb(0x3C0, 0x20);                /* index 0 with PAS=1: video on */
}

void gfx_restore_text(void) {
    gfx_trace("rest-pre");
    /* stop the SVGA device first: while it is enabled it keeps driving
     * the screen and the VGA register replay below has no visible
     * effect.  The VGA state itself is untouched in that path. */
    svga_disable();
    /* The VBE device keeps scanning out its framebuffer too; leaving it
     * enabled means the text-mode replay below is never visible. */
    if (vbe_present()) vbe_write(VBE_ENABLE, 0);
    /* replay the BIOS text-mode snapshot captured at enter time */
    if (snap_done) {
        /* 1. stop video output while the controller is reprogrammed */
        (void)inb(0x3DA);
        outb(0x3C0, 0x00);

        /* 2. sequencer: hold reset, restore SR1..SR4, release with saved SR0 */
        seq_wr(0x00, 0x01);
        for (int i = 1; i < 5; i++) seq_wr((uint8_t)i, snap_seq[i]);
        seq_wr(0x00, snap_seq[0]);

        outb(0x3C2, snap_misc);

        /* 3. CRTC: unlock, restore CR0..CR10, then CR11 and CR12..CR24 */
        outb(0x3D4, 0x11);
        outb(0x3D5, (uint8_t)(inb(0x3D5) & 0x7F));
        for (int i = 0; i < 11; i++) crtc_wr((uint8_t)i, snap_crtc[i]);
        crtc_wr(0x11, (uint8_t)(snap_crtc[11] & 0x7F));
        for (int i = 12; i < 25; i++) crtc_wr((uint8_t)i, snap_crtc[i]);
        crtc_wr(0x11, snap_crtc[11]);            /* restore the lock bit */

        /* 4. graphics controller: every saved plane/mode register */
        for (int i = 0; i < 9; i++) gc_wr((uint8_t)i, snap_gc[i]);

        /* 5. attribute controller: palette 0x00..0x0F and control 0x10..0x13 */
        for (int i = 0; i < 20; i++) ac_wr((uint8_t)i, snap_ac[i]);

        /* 6. DAC palette: all 256 entries back to the BIOS values */
        outb(0x3C8, 0);
        for (int i = 0; i < 768; i++) outb(0x3C9, snap_dac[i]);

        /* 7. put the text font back into plane 2 */
        if (font_saved) restore_font();

        /* 8. re-enable video output (PAS = 1) */
        (void)inb(0x3DA);
        outb(0x3C0, 0x20);
    }

    gfx_trace("rest-post");
    gfx_on = 0;
    if (back) { kfree(back); back = 0; }
    fb = vga_fb;
    pitch = GFX_W;
    draw = fb;
    draw_pitch = pitch;

    /* put the console cells back (the font is restored above, so they
     * render as the text that was on screen when the app started) */
    for (int i = 0; i < 80 * 25; i++) textbuf[i] = text_snap[i];
}

/* ---- primitives ---------------------------------------------------- */

void gfx_clear(uint8_t color) {
    int w = draw_w * gscale;
    int h = draw_h * gscale;
    if (fb_bpp == 32) {
        /* Truecolour target: every pixel is 4 bytes.  The old loop wrote
         * w single bytes per row, i.e. cleared only the first quarter of
         * each line and left the previous frame's glyphs behind on the
         * right three quarters -- which is what garbled the setup pages. */
        int wp = w;
        if (wp > draw_pitch / 4) wp = draw_pitch / 4;
        uint32_t c = pal32[color & 15];
        for (int y = 0; y < h; y++) {
            uint32_t *row = (uint32_t *)(draw + (uint32_t)y * (uint32_t)draw_pitch);
            for (int x = 0; x < wp; x++) row[x] = c;
        }
    } else {
        if (w > draw_pitch) w = draw_pitch;
        for (int y = 0; y < h; y++) {
            uint8_t *row = draw + (uint32_t)(y * draw_pitch);
            for (int x = 0; x < w; x++) row[x] = color;
        }
    }
    if (draw == back) gfx_dirty(0, 0, GFX_W, GFX_H);
}

/* one logical row of `w` pixels at (x,y), expanded by gscale, clipped to
 * the current target and its clip rectangle */
static void px_run(int x, int y, int w, uint8_t color) {
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;
    if (w <= 0 || y < clip_y0 || y > clip_y1) return;
    dirty_touch(x, y, w, 1);
    int sx = x * gscale, sy = y * gscale, sw = w * gscale;
    if (fb_bpp == 32) {
        uint32_t c = pal32[color & 15];
        for (int r = 0; r < gscale; r++) {
            uint32_t *p = (uint32_t *)(draw + (uint32_t)(sy + r) * (uint32_t)draw_pitch +
                                       (uint32_t)sx * 4u);
            for (int i = 0; i < sw; i++) p[i] = c;
        }
        return;
    }
    for (int r = 0; r < gscale; r++) {
        uint8_t *p = draw + (sy + r) * draw_pitch + sx;
        for (int i = 0; i < sw; i++) p[i] = color;
    }
}

void gfx_pixel(int x, int y, uint8_t color) {
    if (x < clip_x0 || x > clip_x1 || y < clip_y0 || y > clip_y1) return;
    px_run(x, y, 1, color);
}

void gfx_hline(int x, int y, int w, uint8_t color) {
    if (y < clip_y0 || y > clip_y1) return;
    /* Clipping away the part left of the target must SHRINK the run, as
     * px_run() and gfx_blit() already do.  Using `+=` here made any window
     * drawn at a negative x (allowed since v0.14) paint its whole caption /
     * border / client background across the screen instead of stopping at
     * the visible edge. */
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;
    if (w <= 0) return;
    px_run(x, y, w, color);
}

void gfx_vline(int x, int y, int h, uint8_t color) {
    if (x < clip_x0 || x > clip_x1) return;
    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }
    if (y + h > clip_y1 + 1) h = clip_y1 + 1 - y;
    if (h <= 0) return;
    for (int i = 0; i < h; i++) px_run(x, y + i, 1, color);
}

void gfx_line(int x0, int y0, int x1, int y1, uint8_t color) {
    int dx = x1 - x0, dy = y1 - y0;
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;
    int steps = adx >= ady ? adx : ady;
    if (steps <= 0) { gfx_pixel(x0, y0, color); return; }
    for (int i = 0; i <= steps; i++) {
        int x = x0 + dx * i / steps;
        int y = y0 + dy * i / steps;
        gfx_pixel(x, y, color);
    }
}

void gfx_rect(int x, int y, int w, int h, uint8_t color) {
    gfx_hline(x, y, w, color);
    gfx_hline(x, y + h - 1, w, color);
    gfx_vline(x, y, h, color);
    gfx_vline(x + w - 1, y, h, color);
}

void gfx_fill_rect(int x, int y, int w, int h, uint8_t color) {
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }
    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;
    if (y + h > clip_y1 + 1) h = clip_y1 + 1 - y;
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        px_run(x, y + j, w, color);
}

/* ---- rounded / shaded primitives (Phase 19) ------------------------- */

static int isqrt_(int v) {
    int s = 0;
    while ((s + 1) * (s + 1) <= v) s++;
    return s;
}

void gfx_fill_round_rect(int x, int y, int w, int h, int r, uint8_t color) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { gfx_fill_rect(x, y, w, h, color); return; }

    gfx_fill_rect(x, y + r, w, h - 2 * r, color);
    for (int i = 0; i < r; i++) {
        int dy = r - 1 - i;
        int dx = r - isqrt_(r * r - dy * dy);
        gfx_hline(x + dx, y + i, w - 2 * dx, color);
        gfx_hline(x + dx, y + h - 1 - i, w - 2 * dx, color);
    }
}

void gfx_round_rect(int x, int y, int w, int h, int r, uint8_t color) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { gfx_rect(x, y, w, h, color); return; }

    gfx_hline(x + r, y, w - 2 * r, color);
    gfx_hline(x + r, y + h - 1, w - 2 * r, color);
    gfx_vline(x, y + r, h - 2 * r, color);
    gfx_vline(x + w - 1, y + r, h - 2 * r, color);
    for (int i = 0; i < r; i++) {
        int dy = r - 1 - i;
        int dx = r - isqrt_(r * r - dy * dy);
        if (dx <= 0) continue;
        gfx_pixel(x + dx, y + i, color);
        gfx_pixel(x + w - 1 - dx, y + i, color);
        gfx_pixel(x + dx, y + h - 1 - i, color);
        gfx_pixel(x + w - 1 - dx, y + h - 1 - i, color);
    }
}

/* Two-tone vertical band with a dithered transition: 16 colours cannot be
 * blended, but alternating 2-pixel runs at increasing density reads as a
 * gradient at this resolution. */
void gfx_vgradient(int x, int y, int w, int h, uint8_t top, uint8_t bot) {
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++) {
        int lvl = (h > 1) ? (j * 8 / (h - 1)) : 0;    /* 0..8 */
        if (lvl <= 1)      gfx_hline(x, y + j, w, top);
        else if (lvl >= 7) gfx_hline(x, y + j, w, bot);
        else {
            for (int i = 0; i < w; i++)
                gfx_pixel(x + i, y + j,
                          (((i / 2) % 4) < lvl - 1) ? top : bot);
        }
    }
}

/* Same band, but the top corners follow the window radius so it can be used
 * as a title bar on a rounded frame. */
void gfx_vgradient_round(int x, int y, int w, int h, int r, uint8_t top, uint8_t bot) {
    if (w <= 0 || h <= 0) return;
    if (r > w / 2) r = w / 2;
    if (r > h) r = h;
    for (int j = 0; j < h; j++) {
        int dx = 0;
        if (j < r) {
            int dy = r - 1 - j;
            dx = r - isqrt_(r * r - dy * dy);
        }
        int lvl = (h > 1) ? (j * 8 / (h - 1)) : 0;
        int ww = w - 2 * dx;
        if (ww <= 0) continue;
        if (lvl <= 1)      gfx_hline(x + dx, y + j, ww, top);
        else if (lvl >= 7) gfx_hline(x + dx, y + j, ww, bot);
        else {
            for (int i = 0; i < ww; i++)
                gfx_pixel(x + dx + i, y + j, (((i / 2) % 4) < lvl - 1) ? top : bot);
        }
    }
}

/* Checkerboard black outside a window edge: no alpha channel exists, but at
 * 2-pixel spacing the eye fills it in as a soft drop shadow. */
void gfx_shadow(int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        for (int i = (j & 1); i < w; i += 2)
            gfx_pixel(x + i, y + j, GFX_BLACK);
}

void gfx_circle(int cx, int cy, int r, uint8_t color) {
    if (r <= 0) { gfx_pixel(cx, cy, color); return; }
    int x = r, y = 0, err = 0;
    while (x >= y) {
        gfx_pixel(cx + x, cy + y, color);
        gfx_pixel(cx - x, cy + y, color);
        gfx_pixel(cx + x, cy - y, color);
        gfx_pixel(cx - x, cy - y, color);
        gfx_pixel(cx + y, cy + x, color);
        gfx_pixel(cx - y, cy + x, color);
        gfx_pixel(cx + y, cy - x, color);
        gfx_pixel(cx - y, cy - x, color);
        if (err <= 0) { y++; err += 2 * y + 1; }
        if (err > 0)  { x--; err -= 2 * x + 1; }
    }
}

void gfx_fill_circle(int cx, int cy, int r, uint8_t color) {
    if (r <= 0) { gfx_pixel(cx, cy, color); return; }
    for (int y = -r; y <= r; y++) {
        int span = 0;
        while (span * span + y * y <= r * r) span++;
        span--;
        gfx_hline(cx - span, cy + y, 2 * span + 1, color);
    }
}

/* ---- high-resolution UI text (N/UI) ---------------------------------
 * The 8x12 face is drawn at 1 physical pixel per glyph bit: at gscale=2 an
 * 8-pixel glyph is 4 logical pixels wide, so text stays crisp instead of
 * being expanded into 16x20 blocks.  At gscale=1 (legacy VGA fallback) the
 * same glyph is downsampled 2x2 to 4x6 logical pixels so layout metrics
 * remain identical in both modes. */
static void px_put_phys(int px, int py, uint8_t color) {
    int minx = clip_x0 * gscale, maxx = (clip_x1 + 1) * gscale;
    int miny = clip_y0 * gscale, maxy = (clip_y1 + 1) * gscale;
    if (px < minx || px >= maxx || py < miny || py >= maxy) return;
    if (fb_bpp == 32) {
        uint32_t *row = (uint32_t *)(draw + (uint32_t)py * (uint32_t)draw_pitch);
        row[px] = pal32[color & 15];
    } else {
        draw[(uint32_t)py * (uint32_t)draw_pitch + (uint32_t)px] = color;
    }
}

void gfx_text(int x, int y, uint8_t color, const char *s) {
    if (!s) return;
    int n = 0;
    while (s[n]) n++;
    if (n <= 0) return;
    if (draw == back) dirty_touch(x, y, n * GFX_GLYPH_W, GFX_GLYPH_H);
    int cx = x;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        const uint8_t *g = (c >= 32 && c <= 126) ? gfx_font_ui[c - 32]
                                                 : gfx_font_ui[0];
        if (gscale >= 2) {
            int px = cx * gscale, py = y * gscale;
            for (int row = 0; row < 12; row++) {
                uint8_t bits = g[row];
                if (!bits) continue;
                for (int col = 0; col < 8; col++)
                    if (bits & (1u << col))
                        px_put_phys(px + col, py + row, color);
            }
        } else {
            /* legacy 1x fallback: 2x2 block OR downsample to 4x6 */
            for (int row = 0; row < 6; row++) {
                uint8_t b0 = g[row * 2], b1 = g[row * 2 + 1];
                for (int col = 0; col < 4; col++) {
                    uint8_t mask = (uint8_t)(3u << (col * 2));
                    if ((b0 & mask) || (b1 & mask))
                        px_put_phys(cx + col, y + row, color);
                }
            }
        }
        cx += GFX_GLYPH_W;
    }
}

int gfx_text_width(const char *s) {
    if (!s) return 0;
    int n = 0;
    while (*s++) n++;
    return n * GFX_GLYPH_W;
}

/* ---- 8x8 UI font --------------------------------------------------
 * Always uses the built-in bitmap font, never the 8x16 VGA plane font.
 * The CDE builds every control from these exact 8-pixel metrics, so
 * labels, list rows and title bars can be sized without clipping. */
void gfx_text8(int x, int y, uint8_t color, const char *s) {
    if (!s) return;
    int cx = x;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 32 && c <= 126) {
            const uint8_t *g = gfx_font8[c - 32];
            for (int row = 0; row < 8; row++) {
                uint8_t bits = g[row];
                for (int col = 0; col < 8; col++)
                    if (bits & (1 << col)) gfx_pixel(cx + col, y + row, color);
            }
        }
        cx += 8;
    }
}

int gfx_text8_width(const char *s) {
    if (!s) return 0;
    int n = 0;
    while (*s++) n++;
    return n * 8;
}

int gfx_text8_height(void) { return 8; }


/* ---- draw targets, blits and bitmaps (v0.9) ------------------------ */

/* Redirect the primitives at a caller-owned buffer of `w` x `h` logical
 * pixels (CDE window client areas).  gfx_end_target() restores the screen. */
void gfx_set_target(uint8_t *buf, int w, int h) {
    if (!buf || w <= 0 || h <= 0) return;
    fb_bpp = 8;                    /* guest/client buffers hold indices */
    draw = buf;
    draw_pitch = w * gscale;
    draw_w = w;
    draw_h = h;
    clip_x0 = 0;  clip_y0 = 0;
    clip_x1 = w - 1;  clip_y1 = h - 1;
}

void gfx_end_target(void) {
    if (base_tgt) { gfx_set_target(base_tgt, base_w, base_h); return; }
    set_screen_target();
}

/* The base target is where drawing lands after gfx_end_target().  Normally
 * that is the screen; while CDE hosts a guest program it is the guest's
 * private 320x200 surface. */
void gfx_set_base(uint8_t *buf, int w, int h) {
    base_tgt = buf;
    base_w = w;
    base_h = h;
    if (buf && w > 0 && h > 0) gfx_set_target(buf, w, h);
    else set_screen_target();
}

/* Copy a physical-pixel bitmap into the current target at logical (dx,dy).
 * Used by the window compositor to place a window's client buffer; the
 * destination region is marked dirty automatically. */
void gfx_blit(const uint8_t *src, int src_pitch, int dx, int dy, int w, int h) {
    if (!src || w <= 0 || h <= 0) return;
    /* Windows may hang off the left/top edge of the screen.  Remember how
     * many source rows/columns were clipped away: the visible part of the
     * client buffer starts at that offset, not at (0,0).  Without this the
     * compositor shifts the whole window content when it is partly off
     * screen.  All offsets are logical pixels; the buffer itself stores
     * physical pixels, so they are scaled by gscale. */
    int sxoff = 0, syoff = 0;
    if (dx < clip_x0) { sxoff = clip_x0 - dx; w -= sxoff; dx = clip_x0; }
    if (dy < clip_y0) { syoff = clip_y0 - dy; h -= syoff; dy = clip_y0; }
    if (dx + w > clip_x1 + 1) w = clip_x1 + 1 - dx;
    if (dy + h > clip_y1 + 1) h = clip_y1 + 1 - dy;
    if (w <= 0 || h <= 0) return;
    int sx = dx * gscale, sw = w * gscale, sh = h * gscale;
    int sox = sxoff * gscale, soy = syoff * gscale;
    for (int j = 0; j < sh; j++) {
        /* destination offset is in BYTES: a 32bpp pixel is four of them.
         * Using the logical x directly here squeezed every row by 4x, which
         * looked like four copies of the desktop side by side. */
        uint8_t *d = draw + (dy * gscale + j) * draw_pitch + sx * (fb_bpp / 8);
        const uint8_t *s = src + (soy + j) * src_pitch + sox;
        if (fb_bpp == 32) {
            uint32_t *d32 = (uint32_t *)d;
            for (int i = 0; i < sw; i++) d32[i] = pal32[s[i] & 15];
        } else {
            for (int i = 0; i < sw; i++) d[i] = s[i];
        }
    }
    if (draw == back) gfx_dirty(dx, dy, w, h);
}

/* raw 8bpp indexed bitmap, one byte per pixel, row-major */
/* Raw (32-bit) save-under: unlike gfx_snapshot() this keeps the exact
 * pixel value instead of quantising to the 16-colour palette, so a
 * restore over a gradient does not leave visible blocks. */

/* ---- 32bpp truecolour primitives (A5) -----------------------------
 * They write raw premultiplied ARGB straight into the draw target
 * and honour gscale (each logical pixel becomes a gscale x gscale
 * block on screen).
 */
static uint8_t snap_quantise(uint32_t v);

static inline uint32_t *px_row(int ly) {
    return (uint32_t *)(draw + (uint32_t)(ly * gscale) *
                        (uint32_t)draw_pitch);
}

void px_fill(int x, int y, int w, int h, px_t c) {
    if (!gfx_on || w <= 0 || h <= 0) return;
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }
    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;
    if (y + h > clip_y1 + 1) h = clip_y1 + 1 - y;
    if (w <= 0 || h <= 0) return;
    dirty_touch(x, y, w, h);
    if (fb_bpp != 32) {
        uint8_t idx = snap_quantise(c);
        for (int r = 0; r < h * gscale; r++) {
            uint8_t *p = draw + (uint32_t)((y * gscale) + r) * (uint32_t)draw_pitch +
                          (uint32_t)((x) * gscale);
            for (int i = 0; i < w * gscale; i++) p[i] = idx;
        }
        return;
    }
    int opaque = (PX_A(c) == 255);
    for (int r = 0; r < h; r++) {
        for (int rr = 0; rr < gscale; rr++) {
            uint32_t *p = (uint32_t *)(draw + (uint32_t)((y + r) * gscale + rr) * (uint32_t)draw_pitch) + (x * gscale);
            if (opaque) { for (int i = 0; i < w * gscale; i++) p[i] = c; }
            else        { for (int i = 0; i < w * gscale; i++) p[i] = blend(c, p[i]); }
        }
    }
}

void px_blit(int dx, int dy, int w, int h, const px_t *src, int src_pitch) {
    if (!gfx_on || !src || w <= 0 || h <= 0) return;
    dirty_touch(dx, dy, w, h);
    for (int j = 0; j < h; j++) {
        int ly = dy + j;
        if (ly < clip_y0 || ly > clip_y1) continue;
        for (int i = 0; i < w; i++) {
            int lx = dx + i;
            if (lx < clip_x0 || lx > clip_x1) continue;
            px_t c = src[j * src_pitch + i];
            if (fb_bpp == 32) {
                for (int rr = 0; rr < gscale; rr++) {
                    uint32_t *p = (uint32_t *)(draw + (uint32_t)(ly * gscale + rr) * (uint32_t)draw_pitch) + lx * gscale;
                    for (int cc = 0; cc < gscale; cc++) p[cc] = blend(c, p[cc]);
                }
            } else {
                uint8_t idx = snap_quantise(c);
                for (int rr = 0; rr < gscale; rr++) {
                    uint8_t *p = draw + (uint32_t)(ly * gscale + rr) * (uint32_t)draw_pitch +
                                  (uint32_t)(lx * gscale);
                    for (int cc = 0; cc < gscale; cc++) p[cc] = idx;
                }
            }
        }
    }
}


/* ---- B3: anti-aliased rounded rectangles --------------------------
 * Four corner masks, one per supported radius, built once at first
 * use.  Coverage is 4x4 supersampling: hit*16 -> alpha 0..255.  The
 * circle test runs in 1/16 units so there is no floating point in
 * the kernel.
 */
static uint8_t *corner_mask[4];
static const int R_LIST[4] = {4, 6, 8, 12};

static void build_corner(int idx) {
    int r = R_LIST[idx], n = r * 2;
    uint8_t *m = (uint8_t *)kmalloc((uint32_t)(n * n));
    if (!m) return;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            int hit = 0;
            for (int sy = 0; sy < 4; sy++) {
                for (int sx = 0; sx < 4; sx++) {
                    int fx = (x * 4 + sx * 2 + 1) - r * 4;
                    int fy = (y * 4 + sy * 2 + 1) - r * 4;
                    if (fx * fx + fy * fy <= r * r * 16) hit++;
                }
            }
            m[y * n + x] = (uint8_t)(hit * 255 / 16);
        }
    }
    corner_mask[idx] = m;
}

static void px_blend_px(int x, int y, px_t c, uint32_t a) {
    if (!gfx_on || a == 0) return;
    if (x < clip_x0 || x > clip_x1 || y < clip_y0 || y > clip_y1) return;
    if (fb_bpp != 32) return;
    if (a > 255) a = 255;
    /* c is premultiplied: scale all four channels by the coverage a. */
    uint32_t aa = (PX_A(c) * a) / 255;
    uint32_t rr = (PX_R(c) * a) / 255;
    uint32_t gg = (PX_G(c) * a) / 255;
    uint32_t bb = (PX_B(c) * a) / 255;
    px_t src = (aa << 24) | (rr << 16) | (gg << 8) | bb;
    for (int rr2 = 0; rr2 < gscale; rr2++) {
        uint32_t *q = (uint32_t *)(draw + (uint32_t)(y * gscale + rr2) * (uint32_t)draw_pitch) + x * gscale;
        for (int cc = 0; cc < gscale; cc++) q[cc] = blend(src, q[cc]);
    }
}

/* Fill a rectangle with rounded corners.  r must be one of R_LIST;
 * otherwise it degrades to a plain px_fill. */
void px_round_rect(int x, int y, int w, int h, int r, px_t c) {
    int idx = -1;
    for (int i = 0; i < 4; i++) if (R_LIST[i] == r) { idx = i; break; }
    if (idx < 0 || w < r * 2 || h < r * 2) { px_fill(x, y, w, h, c); return; }
    if (!corner_mask[idx]) build_corner(idx);
    if (!corner_mask[idx]) { px_fill(x, y, w, h, c); return; }

    /* middle band + top/bottom strips between the corners */
    px_fill(x, y + r, w, h - 2 * r, c);
    px_fill(x + r, y, w - 2 * r, r, c);
    px_fill(x + r, y + h - r, w - 2 * r, r, c);

    /* four corners from the mask, mirrored */
    int n = r * 2;
    const uint8_t *m = corner_mask[idx];
    for (int cy = 0; cy < n; cy++) {
        for (int cx = 0; cx < n; cx++) {
            uint32_t a = m[cy * n + cx];
            if (a == 0) continue;
            px_blend_px(x + cx,             y + cy,             c, a);
            px_blend_px(x + w - 1 - cx,     y + cy,             c, a);
            px_blend_px(x + cx,             y + h - 1 - cy,     c, a);
            px_blend_px(x + w - 1 - cx,     y + h - 1 - cy,     c, a);
        }
    }
}
/* ---- Aero glass (UI pass) -------------------------------------------
 * Separable 5x5 box blur of the pixels already behind a title bar, then an
 * Aero tint blend and a top-down sheen.  Physical pixels: works on the
 * 32bpp back buffer (or any 32bpp target); 8bpp falls back to a tint. */
#define GLASS_MAX_W 640
#define GLASS_MAX_H 32
static uint32_t glass_a[GLASS_MAX_W * GLASS_MAX_H];
static uint32_t glass_b[GLASS_MAX_W * GLASS_MAX_H];

void px_glass_rect(int x, int y, int w, int h, uint32_t tint_rgb, int strength) {
    if (!gfx_on || w <= 0 || h <= 0) return;
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }
    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;
    if (y + h > clip_y1 + 1) h = clip_y1 + 1 - y;
    if (w <= 0 || h <= 0) return;
    if (strength < 0) strength = 0;
    if (strength > 255) strength = 255;
    uint32_t tr = (tint_rgb >> 16) & 255u;
    uint32_t tg = (tint_rgb >> 8) & 255u;
    uint32_t tb = tint_rgb & 255u;
    dirty_touch(x, y, w, h);
    if (fb_bpp != 32) {
        uint8_t idx = snap_quantise(ARGB(strength, tr, tg, tb));
        for (int r = 0; r < h * gscale; r++) {
            uint8_t *p = draw + (uint32_t)(y * gscale + r) * (uint32_t)draw_pitch +
                         (uint32_t)(x * gscale);
            for (int i = 0; i < w * gscale; i++) p[i] = idx;
        }
        return;
    }
    int px0 = x * gscale, py0 = y * gscale;
    int pw = w * gscale, ph = h * gscale;
    if (pw <= 0 || ph <= 0) return;
    if (pw > GLASS_MAX_W || ph > GLASS_MAX_H) {
        px_fill(x, y, w, h, ARGB(strength, tr, tg, tb));
        return;
    }
    for (int yy = 0; yy < ph; yy++) {
        uint32_t *row = (uint32_t *)(draw + (uint32_t)(py0 + yy) * (uint32_t)draw_pitch) + px0;
        for (int xx = 0; xx < pw; xx++) glass_a[yy * pw + xx] = row[xx];
    }
    const int R = 2;
    for (int yy = 0; yy < ph; yy++) {
        for (int xx = 0; xx < pw; xx++) {
            uint32_t r = 0, g = 0, b = 0;
            for (int d = -R; d <= R; d++) {
                int sx = xx + d;
                if (sx < 0) sx = 0;
                if (sx >= pw) sx = pw - 1;
                uint32_t c = glass_a[yy * pw + sx];
                r += (c >> 16) & 255u; g += (c >> 8) & 255u; b += c & 255u;
            }
            glass_b[yy * pw + xx] = ((r / 5u) << 16) | ((g / 5u) << 8) | (b / 5u);
        }
    }
    for (int yy = 0; yy < ph; yy++) {
        uint32_t gloss = (uint32_t)((ph - 1 - yy) * 28 / (ph > 1 ? ph : 1));
        uint32_t *row = (uint32_t *)(draw + (uint32_t)(py0 + yy) * (uint32_t)draw_pitch) + px0;
        for (int xx = 0; xx < pw; xx++) {
            uint32_t r = 0, g = 0, b = 0;
            for (int d = -R; d <= R; d++) {
                int sy = yy + d;
                if (sy < 0) sy = 0;
                if (sy >= ph) sy = ph - 1;
                uint32_t c = glass_b[sy * pw + xx];
                r += (c >> 16) & 255u; g += (c >> 8) & 255u; b += c & 255u;
            }
            r /= 5u; g /= 5u; b /= 5u;
            r = (r * (uint32_t)(255 - strength) + tr * (uint32_t)strength) / 255u;
            g = (g * (uint32_t)(255 - strength) + tg * (uint32_t)strength) / 255u;
            b = (b * (uint32_t)(255 - strength) + tb * (uint32_t)strength) / 255u;
            r += ((255u - r) * gloss) / 255u;
            g += ((255u - g) * gloss) / 255u;
            b += ((255u - b) * gloss) / 255u;
            row[xx] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
}

void px_get(int x, int y, px_t *out) {
    if (!out) return;
    *out = 0;
    if (!gfx_on || x < clip_x0 || x > clip_x1 || y < clip_y0 || y > clip_y1) return;
    if (fb_bpp == 32) {
        uint32_t *p = px_row(y);
        *out = p[x * gscale];
    } else {
        uint8_t *p = draw + (uint32_t)(y * gscale) * (uint32_t)draw_pitch +
                      (uint32_t)(x * gscale);
        *out = pal32[*p & 15];
    }
}
/* Raw save-under snapshot of a logical rectangle at FULL physical-pixel
 * resolution (w*gscale columns x h*gscale rows, row-major, no duplication).
 * The old version stored one sample per logical cell and gfx_bitmap_rgb()
 * smeared that sample across its whole gscale x gscale block; that was
 * invisible for bitmap fonts expanded by gscale, but the high-resolution
 * 8x12 UI font draws single physical pixels and got garbled wherever the
 * mouse cursor passed.  `out` must hold w*gscale*h*gscale entries
 * (gscale <= 2 everywhere in this kernel). */
void gfx_snapshot_rgb(int x, int y, int w, int h, uint32_t *out) {
    if (!out || w <= 0 || h <= 0) return;
    int bytes = fb_bpp / 8;
    int sw = w * gscale, sh = h * gscale;
    int cx0 = clip_x0 * gscale, cx1 = (clip_x1 + 1) * gscale;
    int cy0 = clip_y0 * gscale, cy1 = (clip_y1 + 1) * gscale;
    for (int j = 0; j < sh; j++) {
        int py = y * gscale + j;
        for (int i = 0; i < sw; i++) {
            int px = x * gscale + i;
            if (px < cx0 || px >= cx1 || py < cy0 || py >= cy1) {
                out[j * sw + i] = 0;
                continue;
            }
            uint8_t *p = draw + (uint32_t)py * (uint32_t)draw_pitch +
                         (uint32_t)px * (uint32_t)bytes;
            out[j * sw + i] = (fb_bpp == 32) ? *(uint32_t *)p : (uint32_t)(*p);
        }
    }
}

void gfx_bitmap_rgb(int x, int y, int w, int h, const uint32_t *pix) {
    if (!pix || w <= 0 || h <= 0) return;
    int bytes = fb_bpp / 8;
    int sw = w * gscale, sh = h * gscale;
    int cx0 = clip_x0 * gscale, cx1 = (clip_x1 + 1) * gscale;
    int cy0 = clip_y0 * gscale, cy1 = (clip_y1 + 1) * gscale;
    for (int j = 0; j < sh; j++) {
        int py = y * gscale + j;
        if (py < cy0 || py >= cy1) continue;
        for (int i = 0; i < sw; i++) {
            int px = x * gscale + i;
            if (px < cx0 || px >= cx1) continue;
            uint32_t v = pix[j * sw + i];
            uint8_t *p = draw + (uint32_t)py * (uint32_t)draw_pitch +
                         (uint32_t)px * (uint32_t)bytes;
            if (fb_bpp == 32) *(uint32_t *)p = v;
            else              *p = (uint8_t)v;
        }
    }
    if (draw == back) gfx_dirty(x, y, w, h);
}
void gfx_bitmap(int x, int y, int w, int h, const uint8_t *pix) {
    if (!pix || w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++)
            gfx_pixel(x + i, y + j, pix[j * w + i]);
}

/* same, but palette index 0 is transparent (icons with shaped edges) */
void gfx_bitmap_masked(int x, int y, int w, int h, const uint8_t *pix) {
    if (!pix || w <= 0 || h <= 0) return;
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            uint8_t c = pix[j * w + i];
            if (c) gfx_pixel(x + i, y + j, c);
        }
}

/* read a logical rectangle of the CURRENT target back into `out`
 * (row-major, w*h bytes).  Useful for save-under effects and tests. */
/* Nearest palette entry for a 32bpp pixel.  The snapshot buffer is one
 * byte per pixel (it feeds gfx_bitmap on restore), so a truecolour target
 * has to be quantised back to the 16-colour palette here. */
static uint8_t snap_quantise(uint32_t v) {
    int best = 0, bd = 1 << 30;
    for (int i = 0; i < 16; i++) {
        uint32_t c = pal32[i];
        int dr = (int)((v >> 16) & 0xFF) - (int)((c >> 16) & 0xFF);
        int dg = (int)((v >>  8) & 0xFF) - (int)((c >>  8) & 0xFF);
        int db = (int)( v        & 0xFF) - (int)( c        & 0xFF);
        int d = dr * dr + dg * dg + db * db;
        if (d < bd) { bd = d; best = i; }
        if (!d) break;
    }
    return (uint8_t)best;
}


/* Truecolour horizontal run.  The palette-driven primitives can only
 * express 16 colours, which is why the desktop background could never
 * look like a wallpaper.  This writes raw RGB on a 32bpp target and
 * quantises back to the palette on an 8bpp one. */
void gfx_hline_rgb(int x, int y, int w, uint32_t rgb) {
    if (!gfx_on || w <= 0) return;
    if (y < clip_y0 || y > clip_y1) return;
    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }
    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;
    if (w <= 0) return;
    int bytes = fb_bpp / 8;
    /* A 2x logical pixel is a 2-row, 2-column block; missing the extra
     * rows would leave every other line unpainted. */
    for (int r = 0; r < gscale; r++) {
        uint8_t *p = draw + (y * gscale + r) * draw_pitch + (x * gscale) * bytes;
        if (fb_bpp == 32) {
            uint32_t *q = (uint32_t *)p;
            for (int i = 0; i < w * gscale; i++) q[i] = rgb;
        } else {
            uint8_t idx = snap_quantise(rgb);
            for (int i = 0; i < w * gscale; i++) p[i] = idx;
        }
    }
    if (draw == back) gfx_dirty(x, y, w, 1);
}
void gfx_snapshot(int x, int y, int w, int h, uint8_t *out) {
    if (!out || w <= 0 || h <= 0) return;
    int bytes = fb_bpp / 8;
    for (int j = 0; j < h; j++) {
        int yy = y + j;
        if (yy < clip_y0 || yy > clip_y1) {
            for (int i = 0; i < w; i++) out[j * w + i] = 0;
            continue;
        }
        for (int i = 0; i < w; i++) {
            int xx = x + i;
            if (xx < clip_x0 || xx > clip_x1) { out[j * w + i] = 0; continue; }
            /* One pixel is `bytes` bytes wide, not one.  Indexing by the
             * pixel count read the blue channel of a neighbour and the
             * restore painted solid blocks. */
            uint8_t *p = draw + (yy * gscale) * draw_pitch + (xx * gscale) * bytes;
            if (fb_bpp == 32) out[j * w + i] = snap_quantise(*(uint32_t *)p);
            else              out[j * w + i] = *p;
        }
    }
}
