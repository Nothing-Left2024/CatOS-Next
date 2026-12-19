"""A5: px_t (premultiplied ARGB) + truecolour palette + px_* primitives.

Keeps the old uint8_t palette API working (gfx_pixel etc.) by mapping the
16 indices through a new Aero-style pal_rgb[] table instead of plain EGA.

Run: python build/a5_px.py
"""
import io

NL = chr(10)


def read(p):
    with io.open(p, encoding='utf-8', newline='') as f:
        return f.read()


def write(p, s):
    with io.open(p, 'w', encoding='utf-8', newline='') as f:
        f.write(s)


def sep_of(s):
    return chr(13) + chr(10) if (chr(13) + chr(10)) in s else NL


# ---- 1. include/gfx.h: types + macros + declarations ----------------------
p = 'include/gfx.h'
s = read(p)
sep = sep_of(s)

if 'typedef uint32_t px_t;' not in s:
    TYPES = [
        '',
        '/* ---- 32bpp truecolour (A5) ------------------------------------- */',
        'typedef uint32_t px_t;',
        '/* premultiplied ARGB */',
        '#define PX_A(p)  ((uint32_t)((p) >> 24))',
        '#define PX_R(p)  ((uint32_t)(((p) >> 16) & 0xFF))',
        '#define PX_G(p)  ((uint32_t)(((p) >>  8) & 0xFF))',
        '#define PX_B(p)  ((uint32_t)( (p)       & 0xFF))',
        'static inline px_t px_premul(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {',
        '    if (a == 255) return (0xFFu << 24) | (r << 16) | (g << 8) | b;',
        '    return (a << 24) | (((r * a + 127) / 255) << 16) |',
        '           (((g * a + 127) / 255) << 8) | ((b * a + 127) / 255);',
        '}',
        '#define RGB(r,g,b)    px_premul((r),(g),(b),255)',
        '#define ARGB(a,r,g,b) px_premul((r),(g),(b),(a))',
        '',
        '/* 32bpp primitives (gfx.c) */',
        'void px_fill(int x, int y, int w, int h, px_t c);',
        'void px_blit(int dx, int dy, int w, int h, const px_t *src, int src_pitch);',
        'void px_get(int x, int y, px_t *out);',
        '',
    ]
    # insert before the include guard end or after includes; put near top after guard
    anchor = '#define GFX_H_GUARD'
    if anchor not in s:
        raise SystemExit('gfx guard not found')
    # find end of guard line
    i = s.index(anchor)
    j = s.index(sep, i) + len(sep)
    s = s[:j] + sep.join(TYPES) + s[j:]
    write(p, s)
    print('gfx.h: px_t types added')

# ---- 2. gfx.c: Aero palette + px primitives -------------------------------
p = 'src/gfx.c'
s = read(p)
sep = sep_of(s)

old_pal = '''static void build_pal32(void) {
    static const uint32_t ega[16] = {
        0x000000, 0x0000AA, 0x00AA00, 0x00AAAA,
        0xAA0000, 0xAA00AA, 0xAA5500, 0xAAAAAA,
        0x555555, 0x5555FF, 0x55FF55, 0x55FFFF,
        0xFF5555, 0xFF55FF, 0xFFFF55, 0xFFFFFF,
    };
    for (int i = 0; i < 16; i++) pal32[i] = ega[i];
}'''
new_pal = '''static void build_pal32(void) {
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
}'''
# files may have CRLF
old_pal_crlf = old_pal.replace(NL, sep)
new_pal_crlf = new_pal.replace(NL, sep)
if old_pal in s:
    s = s.replace(old_pal, new_pal, 1)
    print('gfx.c: palette switched to Aero colours')
elif old_pal_crlf in s:
    s = s.replace(old_pal_crlf, new_pal_crlf, 1)
    print('gfx.c: palette switched to Aero colours (crlf)')

if 'void px_fill(' not in s:
    PRIMS = [
        '',
        '/* ---- 32bpp truecolour primitives (A5) -----------------------------',
        ' * They write raw premultiplied ARGB straight into the draw target',
        ' * and honour gscale (each logical pixel becomes a gscale x gscale',
        ' * block on screen).',
        ' */',
        'static inline uint32_t *px_row(int ly) {',
        '    return (uint32_t *)(draw + (uint32_t)(ly * gscale) *',
        '                        (uint32_t)draw_pitch);',
        '}',
        '',
        'void px_fill(int x, int y, int w, int h, px_t c) {',
        '    if (!gfx_on || w <= 0 || h <= 0) return;',
        '    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }',
        '    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }',
        '    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;',
        '    if (y + h > clip_y1 + 1) h = clip_y1 + 1 - y;',
        '    if (w <= 0 || h <= 0) return;',
        '    dirty_touch(x, y, w, h);',
        '    if (fb_bpp != 32) {',
        '        /* palette target: map to the nearest index */',
        '        uint8_t idx = snap_quantise(c);',
        '        for (int r = 0; r < h * gscale; r++) {',
        '            uint8_t *p = draw + (uint32_t)((y * gscale) + r) * (uint32_t)draw_pitch +',
        '                          (uint32_t)((x) * gscale);',
        '            for (int i = 0; i < w * gscale; i++) p[i] = idx;',
        '        }',
        '        return;',
        '    }',
        '    for (int r = 0; r < h; r++) {',
        '        for (int rr = 0; rr < gscale; rr++) {',
        '            uint32_t *p = (uint32_t *)(draw + (uint32_t)((y + r) * gscale + rr) * (uint32_t)draw_pitch) + (x * gscale);',
        '            for (int i = 0; i < w * gscale; i++) p[i] = c;',
        '        }',
        '    }',
        '}',
        '',
        'void px_blit(int dx, int dy, int w, int h, const px_t *src, int src_pitch) {',
        '    if (!gfx_on || !src || w <= 0 || h <= 0) return;',
        '    dirty_touch(dx, dy, w, h);',
        '    for (int j = 0; j < h; j++) {',
        '        int ly = dy + j;',
        '        if (ly < clip_y0 || ly > clip_y1) continue;',
        '        for (int i = 0; i < w; i++) {',
        '            int lx = dx + i;',
        '            if (lx < clip_x0 || lx > clip_x1) continue;',
        '            px_t c = src[j * src_pitch + i];',
        '            if (fb_bpp == 32) {',
        '                for (int rr = 0; rr < gscale; rr++) {',
        '                    uint32_t *p = px_row(ly * gscale + rr) + lx * gscale;',
        '                    for (int cc = 0; cc < gscale; cc++) p[cc] = c;',
        '                }',
        '            } else {',
        '                uint8_t idx = snap_quantise(c);',
        '                for (int rr = 0; rr < gscale; rr++) {',
        '                    uint8_t *p = draw + (uint32_t)(ly * gscale + rr) * (uint32_t)draw_pitch +',
        '                                  (uint32_t)(lx * gscale);',
        '                    for (int cc = 0; cc < gscale; cc++) p[cc] = idx;',
        '                }',
        '            }',
        '        }',
        '    }',
        '}',
        '',
        'void px_get(int x, int y, px_t *out) {',
        '    if (!out) return;',
        '    *out = 0;',
        '    if (!gfx_on || x < clip_x0 || x > clip_x1 || y < clip_y0 || y > clip_y1) return;',
        '    if (fb_bpp == 32) {',
        '        uint32_t *p = px_row(y);',
        '        *out = p[x * gscale];',
        '    } else {',
        '        uint8_t *p = draw + (uint32_t)(y * gscale) * (uint32_t)draw_pitch +',
        '                      (uint32_t)(x * gscale);',
        '        *out = pal32[*p & 15];',
        '    }',
        '}',
        '',
    ]
    anchor = 'void gfx_snapshot_rgb('
    if anchor not in s:
        raise SystemExit('snapshot_rgb anchor missing')
    s = s.replace(anchor, sep.join(PRIMS) + anchor, 1)
    print('gfx.c: px_fill/px_blit/px_get added')

write(p, s)
