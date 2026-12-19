"""B3: anti-aliased rounded rectangle via 4x4 supersampled corner masks.

Integer-only (no FPU on this kernel): coverage = hits*255/16 with the
circle test done in 1/16 units.

Run: python build/b3_round.py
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


p = 'src/gfx.c'
s = read(p)
sep = sep_of(s)

if 'px_round_rect' not in s:
    CODE = sep.join([
        '',
        '/* ---- B3: anti-aliased rounded rectangles --------------------------',
        ' * Four corner masks, one per supported radius, built once at first',
        ' * use.  Coverage is 4x4 supersampling: hit*16 -> alpha 0..255.  The',
        ' * circle test runs in 1/16 units so there is no floating point in',
        ' * the kernel.',
        ' */',
        'static uint8_t *corner_mask[4];',
        'static const int R_LIST[4] = {4, 6, 8, 12};',
        '',
        'static void build_corner(int idx) {',
        '    int r = R_LIST[idx], n = r * 2;',
        '    uint8_t *m = (uint8_t *)kmalloc((uint32_t)(n * n));',
        '    if (!m) return;',
        '    for (int y = 0; y < n; y++) {',
        '        for (int x = 0; x < n; x++) {',
        '            int hit = 0;',
        '            for (int sy = 0; sy < 4; sy++) {',
        '                for (int sx = 0; sx < 4; sx++) {',
        '                    int fx = (x * 4 + sx * 2 + 1) - r * 4;',
        '                    int fy = (y * 4 + sy * 2 + 1) - r * 4;',
        '                    if (fx * fx + fy * fy <= r * r * 16) hit++;',
        '                }',
        '            }',
        '            m[y * n + x] = (uint8_t)(hit * 255 / 16);',
        '        }',
        '    }',
        '    corner_mask[idx] = m;',
        '}',
        '',
        'static void px_blend_px(int x, int y, px_t c, uint32_t a) {',
        '    if (!gfx_on || a == 0) return;',
        '    if (x < clip_x0 || x > clip_x1 || y < clip_y0 || y > clip_y1) return;',
        '    if (fb_bpp != 32) return;',
        '    px_t src = ARGB(a, PX_R(c), PX_G(c), PX_B(c));',
        '    for (int rr = 0; rr < gscale; rr++) {',
        '        uint32_t *q = (uint32_t *)(draw + (uint32_t)(y * gscale + rr) * (uint32_t)draw_pitch) + x * gscale;',
        '        for (int cc = 0; cc < gscale; cc++) q[cc] = blend(src, q[cc]);',
        '    }',
        '}',
        '',
        '/* Fill a rectangle with rounded corners.  r must be one of R_LIST;',
        ' * otherwise it degrades to a plain px_fill. */',
        'void px_round_rect(int x, int y, int w, int h, int r, px_t c) {',
        '    int idx = -1;',
        '    for (int i = 0; i < 4; i++) if (R_LIST[i] == r) { idx = i; break; }',
        '    if (idx < 0 || w < r * 2 || h < r * 2) { px_fill(x, y, w, h, c); return; }',
        '    if (!corner_mask[idx]) build_corner(idx);',
        '    if (!corner_mask[idx]) { px_fill(x, y, w, h, c); return; }',
        '',
        '    /* middle band + top/bottom strips between the corners */',
        '    px_fill(x, y + r, w, h - 2 * r, c);',
        '    px_fill(x + r, y, w - 2 * r, r, c);',
        '    px_fill(x + r, y + h - r, w - 2 * r, r, c);',
        '',
        '    /* four corners from the mask, mirrored */',
        '    int n = r * 2;',
        '    const uint8_t *m = corner_mask[idx];',
        '    uint32_t ca = PX_A(c);',
        '    for (int cy = 0; cy < n; cy++) {',
        '        for (int cx = 0; cx < n; cx++) {',
        '            uint32_t a = m[cy * n + cx];',
        '            if (a == 0) continue;',
        '            a = (a * ca) >> 8;',
        '            px_blend_px(x + cx,             y + cy,             c, a);',
        '            px_blend_px(x + w - 1 - cx,     y + cy,             c, a);',
        '            px_blend_px(x + cx,             y + h - 1 - cy,     c, a);',
        '            px_blend_px(x + w - 1 - cx,     y + h - 1 - cy,     c, a);',
        '        }',
        '    }',
        '}',
        '',
    ])
    anchor = 'void px_get(int x, int y, px_t *out) {'
    if anchor not in s:
        raise SystemExit('px_get anchor missing')
    s = s.replace(anchor, CODE + anchor, 1)
    write(p, s)
    print('B3: px_round_rect added to gfx.c')

# declare in gfx.h
p = 'include/gfx.h'
s = read(p)
if 'px_round_rect' not in s:
    anchor = 'void px_get(int x, int y, px_t *out);'
    if anchor not in s:
        raise SystemExit('px_get decl missing')
    s = s.replace(anchor, anchor + NL + 'void px_round_rect(int x, int y, int w, int h, int r, px_t c);', 1)
    write(p, s)
    print('B3: px_round_rect declared')
