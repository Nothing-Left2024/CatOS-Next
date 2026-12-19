"""B2: px_fill / px_blit honour alpha (premultiplied over).

Also adds build/test/blit_test.c for host-side verification.

Run: python build/b2_blit.py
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


# ---- 1. gfx.c: alpha-aware px_fill / px_blit -----------------------------
p = 'src/gfx.c'
s = read(p)
sep = sep_of(s)

# px_fill: replace the solid fill loop with an alpha-aware one
old_fill = '''        '    for (int r = 0; r < h; r++) {', '''
# locate the function body by markers
start = s.find('void px_fill(int x, int y, int w, int h, px_t c) {')
if start < 0:
    raise SystemExit('px_fill not found')
end = s.find('void px_blit(', start)
if end < 0:
    raise SystemExit('px_blit not found')

NEW_FILL = sep.join([
    'void px_fill(int x, int y, int w, int h, px_t c) {',
    '    if (!gfx_on || w <= 0 || h <= 0) return;',
    '    if (x < clip_x0) { w -= clip_x0 - x; x = clip_x0; }',
    '    if (y < clip_y0) { h -= clip_y0 - y; y = clip_y0; }',
    '    if (x + w > clip_x1 + 1) w = clip_x1 + 1 - x;',
    '    if (y + h > clip_y1 + 1) h = clip_y1 + 1 - y;',
    '    if (w <= 0 || h <= 0) return;',
    '    dirty_touch(x, y, w, h);',
    '    if (fb_bpp != 32) {',
    '        uint8_t idx = snap_quantise(c);',
    '        for (int r = 0; r < h * gscale; r++) {',
    '            uint8_t *p = draw + (uint32_t)((y * gscale) + r) * (uint32_t)draw_pitch +',
    '                          (uint32_t)((x) * gscale);',
    '            for (int i = 0; i < w * gscale; i++) p[i] = idx;',
    '        }',
    '        return;',
    '    }',
    '    int opaque = (PX_A(c) == 255);',
    '    for (int r = 0; r < h; r++) {',
    '        for (int rr = 0; rr < gscale; rr++) {',
    '            uint32_t *p = (uint32_t *)(draw + (uint32_t)((y + r) * gscale + rr) * (uint32_t)draw_pitch) + (x * gscale);',
    '            if (opaque) { for (int i = 0; i < w * gscale; i++) p[i] = c; }',
    '            else        { for (int i = 0; i < w * gscale; i++) p[i] = blend(c, p[i]); }',
    '        }',
    '    }',
    '}',
    '',
    '',
])

# px_blit: alpha-aware
end2 = s.find('void px_get(', end)
if end2 < 0:
    raise SystemExit('px_get not found')
NEW_BLIT = sep.join([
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
    '                    uint32_t *p = (uint32_t *)(draw + (uint32_t)(ly * gscale + rr) * (uint32_t)draw_pitch) + lx * gscale;',
    '                    for (int cc = 0; cc < gscale; cc++) p[cc] = blend(c, p[cc]);',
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
    '',
])

s = s[:start] + NEW_FILL + NEW_BLIT + s[end2:]
write(p, s)
print('B2: px_fill/px_blit now alpha-aware')

# ---- 2. build/test/blit_test.c -------------------------------------------
TEST = [
    '/* Host-side unit test for px_fill/px_blit alpha handling (plan B2).',
    ' * Self-contained model of a 32bpp target (no kernel headers).',
    ' * Build: gcc -O2 -o build/test/blit_test build/test/blit_test.c',
    ' */',
    '#include <stdio.h>',
    '#include <stdint.h>',
    '#include <assert.h>',
    '#include <string.h>',
    '',
    'typedef uint32_t px_t;',
    '#define PX_A(p) ((uint32_t)((p) >> 24))',
    '#define PX_R(p) ((uint32_t)(((p) >> 16) & 0xFF))',
    '#define PX_G(p) ((uint32_t)(((p) >> 8) & 0xFF))',
    '#define PX_B(p) ((uint32_t)((p) & 0xFF))',
    'static inline px_t px_premul(uint32_t r, uint32_t g, uint32_t b, uint32_t a) {',
    '    if (a == 255) return (0xFFu << 24) | (r << 16) | (g << 8) | b;',
    '    return (a << 24) | (((r * a + 127) / 255) << 16) |',
    '           (((g * a + 127) / 255) << 8) | ((b * a + 127) / 255);',
    '}',
    '#define RGB(r,g,b) px_premul((r),(g),(b),255)',
    '#define ARGB(a,r,g,b) px_premul((r),(g),(b),(a))',
    'static inline px_t blend(px_t src, px_t dst) {',
    '    uint32_t ia = 255u - PX_A(src);',
    '    if (ia == 255u) return dst;',
    '    if (ia == 0) return src;',
    '    uint32_t d = ((dst & 0x00FF00FFu) * ia >> 8) & 0x00FF00FFu;',
    '    uint32_t e = (((dst >> 8) & 0x00FF00FFu) * ia) & 0xFF00FF00u;',
    '    return src + (d | e);',
    '}',
    '',
    '#define W 16',
    '#define H 16',
    'static px_t fb[W * H];',
    'static void reset(void) { for (int i = 0; i < W*H; i++) fb[i] = RGB(0,0,0); }',
    'static void pfill(int x, int y, int w, int h, px_t c) {',
    '    if (x < 0) { w += x; x = 0; }',
    '    if (y < 0) { h += y; y = 0; }',
    '    if (x + w > W) w = W - x;',
    '    if (y + h > H) h = H - y;',
    '    if (w <= 0 || h <= 0) return;',
    '    for (int r = 0; r < h; r++)',
    '        for (int i = 0; i < w; i++)',
    '            fb[(y+r)*W + (x+i)] = blend(c, fb[(y+r)*W + (x+i)]);',
    '}',
    'static void pblit(int dx, int dy, int w, int h, const px_t *src, int sp) {',
    '    for (int j = 0; j < h; j++) {',
    '        int ly = dy + j;',
    '        if (ly < 0 || ly >= H) continue;',
    '        for (int i = 0; i < w; i++) {',
    '            int lx = dx + i;',
    '            if (lx < 0 || lx >= W) continue;',
    '            fb[ly*W + lx] = blend(src[j*sp + i], fb[ly*W + lx]);',
    '        }',
    '    }',
    '}',
    '',
    'int main(void) {',
    '    int n = 0;',
    '    reset(); pfill(2,2,4,4,RGB(255,0,0));',
    '    assert(fb[2*W+2] == RGB(255,0,0)); assert(fb[5*W+5] == RGB(255,0,0)); n++;',
    '    assert(fb[1*W+1] == RGB(0,0,0)); n++;',
    '    reset(); pfill(-2,-2,4,4,RGB(0,255,0));',
    '    assert(fb[0] == RGB(0,255,0)); n++;',
    '    reset(); pfill(14,14,4,4,RGB(0,0,255));',
    '    assert(fb[15*W+15] == RGB(0,0,255)); n++;',
    '    reset(); pfill(0,0,W,H,ARGB(128,255,255,255));',
    '    assert(PX_R(fb[0]) >= 0x7F && PX_R(fb[0]) <= 0x81); n++;',
    '    reset();',
    '    px_t src[4] = { RGB(255,0,0), ARGB(128,255,255,255), RGB(0,255,0), ARGB(0,1,2,3) };',
    '    pblit(0,0,2,2,src,2);',
    '    assert(fb[0] == RGB(255,0,0)); n++;',
    '    assert(PX_R(fb[1]) >= 0x7F && PX_R(fb[1]) <= 0x81); n++;',
    '    assert(fb[2*W+2] == RGB(0,255,0)); n++;',
    '    reset(); pfill(5,5,1,1,RGB(9,8,7));',
    '    assert(fb[5*W+5] == RGB(9,8,7)); n++;',
    '    printf("blit OK (%d cases)\\n", n);',
    '    return 0;',
    '}',
    '',
]
with io.open('build/test/blit_test.c', 'w', encoding='utf-8', newline='') as f:
    f.write(NL.join(TEST))
print('blit_test.c written')
