#ifndef GFX_H_GUARD
#define GFX_H_GUARD
#include <stdint.h>

/* ---- 32bpp truecolour (A5) ------------------------------------- */
typedef uint32_t px_t;
/* premultiplied ARGB */
#define PX_A(p)  ((uint32_t)((p) >> 24))
#define PX_R(p)  ((uint32_t)(((p) >> 16) & 0xFF))
#define PX_G(p)  ((uint32_t)(((p) >>  8) & 0xFF))
#define PX_B(p)  ((uint32_t)( (p)       & 0xFF))
static inline px_t px_premul(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {
    if (a == 255) return (0xFFu << 24) | (r << 16) | (g << 8) | b;
    return (a << 24) | (((r * a + 127) / 255) << 16) |
           (((g * a + 127) / 255) << 8) | ((b * a + 127) / 255);
}
#define RGB(r,g,b)    px_premul((r),(g),(b),255)
#define ARGB(a,r,g,b) px_premul((r),(g),(b),(a))

static inline px_t blend(px_t src, px_t dst) {
    uint32_t ia = 255u - PX_A(src);
    if (ia == 255u) return dst;
    if (ia == 0) return src;
    uint32_t d = ((dst & 0x00FF00FFu) * ia >> 8) & 0x00FF00FFu;
    uint32_t e = (((dst >> 8) & 0x00FF00FFu) * ia) & 0xFF00FF00u;
    return src + (d | e);
}


/* 32bpp primitives (gfx.c) */
void px_fill(int x, int y, int w, int h, px_t c);
void px_blit(int dx, int dy, int w, int h, const px_t *src, int src_pitch);
void px_get(int x, int y, px_t *out);
void px_round_rect(int x, int y, int w, int h, int r, px_t c);
/* Aero glass: box-blur the pixels already on the current target behind
 * (x,y,w,h) and blend an Aero tint + vertical sheen over them.  32bpp
 * only; safe to call on the back buffer during window compositing. */
void px_glass_rect(int x, int y, int w, int h, uint32_t tint_rgb, int strength);


/*
 * CatOS graphics layer - 320x200, 256-colour indexed raster.
 *
 * The kernel boots in text mode; gfx_enter_mode13h() switches to the
 * graphics mode and gfx_restore_text() puts the 80x25 console back.  The
 * framebuffer lives at 0xA0000 on a plain VGA, or in the VMware SVGA
 * device's linear framebuffer when one is present -- either way the
 * primitives below hide the difference; only gfx_fb() exposes it.
 *
 * Colors 0..15 mirror the classic VGA/EGA palette (see enum below).  All
 * primitives bounds-check their coordinates.
 */

/* Logical screen.  Raised from 320x200 to 640x480 once the Bochs VBE
 * truecolour path worked: the old size left no room for a 16px font or
 * any Aero-style translucency.  The guest surface inside CDE keeps its
 * own 320x200 space and is scaled into a window, so CE programs drawn
 * against the old size still render correctly. */
extern int gfx_w, gfx_h;
#define GFX_W (gfx_w)
#define GFX_H (gfx_h)

enum gfx_color {
    GFX_BLACK = 0,   GFX_BLUE = 1,    GFX_GREEN = 2,    GFX_CYAN = 3,
    GFX_RED = 4,     GFX_MAGENTA = 5, GFX_BROWN = 6,    GFX_GREY = 7,
    GFX_DARKGREY = 8, GFX_LBLUE = 9,  GFX_LGREEN = 10,  GFX_LCYAN = 11,
    GFX_LRED = 12,   GFX_LMAGENTA = 13, GFX_YELLOW = 14, GFX_WHITE = 15
};

/* mode switch: returns 1 when a framebuffer is live, 0 when every path
 * failed (the text console is restored before returning 0) */
int      gfx_enter_mode13h(void);
void     gfx_restore_text(void);
int      gfx_active(void);

/* which path is live: 0 = text, 1 = VGA mode 13h, 2 = VMware SVGA */
int      gfx_mode(void);
/* 1 for a 320x200 target, 2 when an SVGA 640x400 mode renders the UI at 2x */
int      gfx_scale(void);
int      gfx_width(void);            /* physical pixels (GFX_W * gfx_scale()) */
int      gfx_height(void);
const char *gfx_mode_name(void);     /* printable description */

/* Change the display scale at runtime: 1 = 320x200, 2 = SVGA 640x400.
 * Returns 0 on success, -1 when the active GPU cannot change mode (plain
 * VGA mode 13h) or the requested scale is invalid.  The caller (CDE) must
 * reallocate its window buffers afterwards since their size is gscale-dependent. */
int      gfx_set_scale(int scale);

/* framebuffer access: GFX_W * GFX_H bytes, one byte per pixel.  The
 * pointer is 0xA0000 for a plain VGA and the SVGA linear framebuffer on a
 * VMware guest, so treat it as opaque and prefer the primitives. */
uint8_t *gfx_fb(void);
/* bytes per scanline of the active target (320 on plain VGA, whatever the
 * SVGA device reports otherwise) -- needed by code that saves/restores
 * pixels directly instead of through the primitives */
int      gfx_pitch(void);
int      gfx_bpp(void);

/* primitives */
void gfx_clear(uint8_t color);
void gfx_pixel(int x, int y, uint8_t color);
void gfx_hline_rgb(int x, int y, int w, uint32_t rgb);
void gfx_hline(int x, int y, int w, uint8_t color);
void gfx_vline(int x, int y, int h, uint8_t color);
void gfx_line(int x0, int y0, int x1, int y1, uint8_t color);
void gfx_rect(int x, int y, int w, int h, uint8_t color);
void gfx_fill_rect(int x, int y, int w, int h, uint8_t color);
void gfx_circle(int cx, int cy, int r, uint8_t color);

/* ---- themed window drawing (Phase 19) --------------------------------
 * The 320x200 desktop uses 16 fixed colours, so a "gradient" is dithered
 * rather than blended, and a shadow is a checkerboard of black -- both read
 * as smooth at this size and cost nothing. */
void gfx_fill_round_rect(int x, int y, int w, int h, int r, uint8_t color);
void gfx_round_rect(int x, int y, int w, int h, int r, uint8_t color);
void gfx_vgradient(int x, int y, int w, int h, uint8_t top, uint8_t bot);
void gfx_vgradient_round(int x, int y, int w, int h, int r, uint8_t top, uint8_t bot);
void gfx_shadow(int x, int y, int w, int h);
void gfx_fill_circle(int cx, int cy, int r, uint8_t color);

/* High-resolution UI text (N/UI): an 8x12 physical-pixel face (Tahoma 11)
 * drawn one physical pixel per glyph bit, so it stays crisp instead of
 * being doubled into 16x20 blocks by gscale.  In logical CDE coordinates
 * each glyph occupies GFX_GLYPH_W x GFX_GLYPH_H (4 x 6 logical = 8 x 12
 * physical at 2x), making the UI text both sharper and noticeably smaller
 * than the old 8x10-logical bitmap. */
#define GFX_GLYPH_W 4
#define GFX_GLYPH_H 6
void gfx_text(int x, int y, uint8_t color, const char *s);
int  gfx_text_width(const char *s);
int  gfx_text_height(void);

/* Legacy 8x8 text, kept for CE apps that explicitly want tiny labels.
 * The CDE itself uses gfx_text() (crisp 8x12) -- see above. */
void gfx_text8(int x, int y, uint8_t color, const char *s);
int  gfx_text8_width(const char *s);
int  gfx_text8_height(void);

/* ---- v0.9: double buffering, draw targets, bitmaps ------------------ */

/* Copy the dirty rectangles of the off-screen buffer to video memory.
 * No-op when the machine could not afford a back buffer (direct mode). */
void gfx_flush(void);
void gfx_flush_all(void);            /* always copy everything */
void gfx_dirty(int x, int y, int w, int h);

/* Redirect the primitives at a caller-owned w x h buffer (CDE window
 * client areas).  gfx_end_target() returns to the screen. */
void gfx_set_target(uint8_t *buf, int w, int h);
void gfx_end_target(void);
/* Make buf the *base* target: gfx_end_target() returns to it instead of the
 * screen.  CDE uses this to host a guest program's screen in a window.
 * gfx_set_base(NULL,0,0) restores the normal behaviour. */
void gfx_set_base(uint8_t *buf, int w, int h);

/* Copy a physical-pixel bitmap (src_pitch bytes per row) into the current
 * target at logical (dx,dy); the region is marked dirty. */
void gfx_blit(const uint8_t *src, int src_pitch, int dx, int dy, int w, int h);

/* Raw 8bpp indexed bitmaps, one byte per pixel, row-major.
 * gfx_bitmap_masked() treats palette index 0 as transparent. */
void gfx_bitmap(int x, int y, int w, int h, const uint8_t *pix);
void gfx_snapshot_rgb(int x, int y, int w, int h, uint32_t *out);
void gfx_bitmap_rgb(int x, int y, int w, int h, const uint32_t *pix);
void gfx_bitmap_masked(int x, int y, int w, int h, const uint8_t *pix);

/* Read a logical rectangle of the current target back into `out`. */
void gfx_snapshot(int x, int y, int w, int h, uint8_t *out);


#endif

