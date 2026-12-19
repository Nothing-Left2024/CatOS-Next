"""Two fixes:

1. Cursor trails on 32bpp: gfx_snapshot() quantises the truecolour pixel to
   the 16-colour palette, so restoring over the gradient leaves blocks.
   Add gfx_snapshot_rgb()/gfx_bitmap_rgb() that keep the raw uint32_t.

2. Text too small at 640x480: go back to a 320x240 logical desktop with
   gscale=2 (physical 640x480).  Every logical pixel is drawn as a 2x2
   block, so glyphs are physically 16x20 instead of 8x10.

Run: python build/fix_trail_scale.py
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


# ---- 1. gfx.c: raw snapshot / bitmap ---------------------------------------
p = 'src/gfx.c'
s = read(p)
sep = sep_of(s)

if 'gfx_snapshot_rgb' not in s:
    FUNCS = [
        '/* Raw (32-bit) save-under: unlike gfx_snapshot() this keeps the exact',
        ' * pixel value instead of quantising to the 16-colour palette, so a',
        ' * restore over a gradient does not leave visible blocks. */',
        'void gfx_snapshot_rgb(int x, int y, int w, int h, uint32_t *out) {',
        '    if (!out || w <= 0 || h <= 0) return;',
        '    int bytes = fb_bpp / 8;',
        '    for (int j = 0; j < h; j++) {',
        '        int ly = y + j;',
        '        if (ly < clip_y0 || ly > clip_y1) {',
        '            for (int i = 0; i < w; i++) out[j * w + i] = 0;',
        '            continue;',
        '        }',
        '        for (int i = 0; i < w; i++) {',
        '            int lx = x + i;',
        '            if (lx < clip_x0 || lx > clip_x1) { out[j * w + i] = 0; continue; }',
        '            uint8_t *p = draw + (ly * gscale) * draw_pitch + (lx * gscale) * bytes;',
        '            out[j * w + i] = (fb_bpp == 32) ? *(uint32_t *)p : (uint32_t)(*p);',
        '        }',
        '    }',
        '}',
        '',
        'void gfx_bitmap_rgb(int x, int y, int w, int h, const uint32_t *pix) {',
        '    if (!pix || w <= 0 || h <= 0) return;',
        '    int bytes = fb_bpp / 8;',
        '    for (int j = 0; j < h; j++) {',
        '        int ly = y + j;',
        '        if (ly < clip_y0 || ly > clip_y1) continue;',
        '        for (int i = 0; i < w; i++) {',
        '            int lx = x + i;',
        '            if (lx < clip_x0 || lx > clip_x1) continue;',
        '            uint32_t v = pix[j * w + i];',
        '            for (int r = 0; r < gscale; r++) {',
        '                uint8_t *p = draw + (ly * gscale + r) * draw_pitch + (lx * gscale) * bytes;',
        '                if (fb_bpp == 32) {',
        '                    uint32_t *q = (uint32_t *)p;',
        '                    for (int c = 0; c < gscale; c++) q[c] = v;',
        '                } else {',
        '                    for (int c = 0; c < gscale; c++) p[c] = (uint8_t)v;',
        '                }',
        '            }',
        '        }',
        '    }',
        '    if (draw == back) gfx_dirty(x, y, w, h);',
        '}',
        '',
    ]
    anchor = 'void gfx_bitmap(int x, int y, int w, int h, const uint8_t *pix) {'
    if anchor not in s:
        raise SystemExit('gfx_bitmap not found')
    s = s.replace(anchor, sep.join(FUNCS) + anchor, 1)
    print('raw snapshot API added to gfx.c')

# ---- 2. gfx_hline_rgb must cover all gscale rows --------------------------
old_hline = (
    '    int bytes = fb_bpp / 8;' + NL +
    '    uint8_t *p = draw + (y * gscale) * draw_pitch + (x * gscale) * bytes;' + NL +
    '    if (fb_bpp == 32) {' + NL +
    '        uint32_t *q = (uint32_t *)p;' + NL +
    '        for (int i = 0; i < w * gscale; i++) q[i] = rgb;' + NL +
    '    } else {' + NL +
    '        uint8_t idx = snap_quantise(rgb);' + NL +
    '        for (int i = 0; i < w * gscale; i++) p[i] = idx;' + NL +
    '    }' + NL +
    '    if (draw == back) gfx_dirty(x, y, w, 1);'
)
old_hline_crlf = old_hline.replace(NL, sep)

if (old_hline in s) or (old_hline_crlf in s):
    key = old_hline if old_hline in s else old_hline_crlf
    new_body = sep.join([
        '    int bytes = fb_bpp / 8;',
        '    /* A 2x logical pixel is a 2-row, 2-column block; missing the extra',
        '     * rows would leave every other line unpainted. */',
        '    for (int r = 0; r < gscale; r++) {',
        '        uint8_t *p = draw + (y * gscale + r) * draw_pitch + (x * gscale) * bytes;',
        '        if (fb_bpp == 32) {',
        '            uint32_t *q = (uint32_t *)p;',
        '            for (int i = 0; i < w * gscale; i++) q[i] = rgb;',
        '        } else {',
        '            uint8_t idx = snap_quantise(rgb);',
        '            for (int i = 0; i < w * gscale; i++) p[i] = idx;',
        '        }',
        '    }',
        '    if (draw == back) gfx_dirty(x, y, w, 1);',
    ])
    s = s.replace(key, new_body, 1)
    print('gfx_hline_rgb scales over gscale rows')
else:
    print('gfx_hline_rgb body already updated or unexpected')

# ---- 3. gfx.c: ladder uses 2x physical with gscale=2 ----------------------
ladder_old = [
    'if (vbe_enter(GFX_W, GFX_H, 32)) {',
    '        screen_bpp = 32; gscale = 1; gmode = 1;',
    '        gfx_trace("mode=vbe 32bpp linear");',
    '    } else if (vbe_enter(GFX_W, GFX_H, 8)) {',
    '        screen_bpp = 8; gscale = 1; gmode = 1;',
    '        gfx_trace("mode=vbe 8bpp linear");',
]
ladder_new = [
    'if (vbe_enter(GFX_W * 2, GFX_H * 2, 32)) {',
    '        screen_bpp = 32; gscale = 2; gmode = 1;',
    '        gfx_trace("mode=vbe 32bpp linear 2x");',
    '    } else if (vbe_enter(GFX_W * 2, GFX_H * 2, 8)) {',
    '        screen_bpp = 8; gscale = 2; gmode = 1;',
    '        gfx_trace("mode=vbe 8bpp linear 2x");',
    '    } else if (vbe_enter(GFX_W, GFX_H, 32)) {',
    '        screen_bpp = 32; gscale = 1; gmode = 1;',
    '        gfx_trace("mode=vbe 32bpp linear 1x");',
    '    } else if (vbe_enter(GFX_W, GFX_H, 8)) {',
    '        screen_bpp = 8; gscale = 1; gmode = 1;',
    '        gfx_trace("mode=vbe 8bpp linear 1x");',
]
a = sep.join(ladder_old)
b = sep.join(ladder_new)
if a in s:
    s = s.replace(a, b, 1)
    print('vbe ladder: 2x first, then 1x')
else:
    print('vbe ladder unchanged (maybe already edited?)')

# svga 32bpp branch: 2x physical
sv_old = sep.join([
    '} else if (svga_enter(GFX_W, GFX_H, 32)) {',
])
sv_new = sep.join([
    '} else if (svga_enter(GFX_W * 2, GFX_H * 2, 32)) {',
])
if sv_old in s:
    s = s.replace(sv_old, sv_new, 1)
    s = s.replace('screen_bpp = 32; gscale = 1; gmode = 2;\n        gfx_trace("mode=svga 32bpp linear");',
                  'screen_bpp = 32; gscale = 2; gmode = 2;\n        gfx_trace("mode=svga 32bpp linear 2x");', 1)
    s = s.replace('screen_bpp = 32; gscale = 1; gmode = 2;\r\n        gfx_trace("mode=svga 32bpp linear");',
                  'screen_bpp = 32; gscale = 2; gmode = 2;\r\n        gfx_trace("mode=svga 32bpp linear 2x");', 1)
    print('svga 32bpp now 2x')

sv8_old = sep.join([
    '} else if (svga_enter(GFX_W, GFX_H, 8)) {',
])
sv8_new = sep.join([
    '} else if (svga_enter(GFX_W * 2, GFX_H * 2, 8)) {',
])
if sv8_old in s:
    s = s.replace(sv8_old, sv8_new, 1)
    s = s.replace('screen_bpp = 8; gscale = 1; gmode = 2;\n        gfx_trace("mode=svga 320x200x8 linear");',
                  'screen_bpp = 8; gscale = 2; gmode = 2;\n        gfx_trace("mode=svga 8bpp linear 2x");', 1)
    s = s.replace('screen_bpp = 8; gscale = 1; gmode = 2;\r\n        gfx_trace("mode=svga 320x200x8 linear");',
                  'screen_bpp = 8; gscale = 2; gmode = 2;\r\n        gfx_trace("mode=svga 8bpp linear 2x");', 1)
    print('svga 8bpp now 2x')

# the old 2x-8bpp duplicate branch is now redundant; drop it
dup = sep.join([
    '} else if (svga_enter(GFX_W * 2, GFX_H * 2, 8)) {',
    '        screen_bpp = 8; gscale = 2; gmode = 2;',
    '        gfx_trace("mode=svga 640x400x8 linear (2x)");',
])
if dup in s and s.count('svga_enter(GFX_W * 2, GFX_H * 2, 8)') > 1:
    s = s.replace(dup, '', 1)
    print('removed duplicate 2x-8bpp branch')

write(p, s)

# ---- 4. gfx.h: GFX_W/H 320x240 + declarations -----------------------------
p = 'include/gfx.h'
s = read(p)
s = s.replace('#define GFX_W 640', '#define GFX_W 320')
s = s.replace('#define GFX_H 480', '#define GFX_H 240')
if 'gfx_snapshot_rgb' not in s:
    anchor = 'void gfx_bitmap(int x, int y, int w, int h, const uint8_t *pix);'
    if anchor not in s:
        raise SystemExit('gfx_bitmap decl missing')
    s = s.replace(anchor, anchor + sep_of(s) +
                  'void gfx_snapshot_rgb(int x, int y, int w, int h, uint32_t *out);' + sep_of(s) +
                  'void gfx_bitmap_rgb(int x, int y, int w, int h, const uint32_t *pix);', 1)
write(p, s)
print('gfx.h: GFX_W/H = 320x240, raw decls added')

# ---- 5. cde.c: cursor uses raw snapshot, sizes back to 320x240 era --------
p = 'src/cde.c'
s = read(p)
sep = sep_of(s)

s = s.replace('static uint8_t cur_bg[CUR_H][CUR_W];', 'static uint32_t cur_bg[CUR_H][CUR_W];', 1)
s = s.replace('gfx_bitmap(cur_x, cur_y, CUR_W, CUR_H, &cur_bg[0][0]);',
              'gfx_bitmap_rgb(cur_x, cur_y, CUR_W, CUR_H, &cur_bg[0][0]);', 1)
s = s.replace('gfx_snapshot(cur_x, cur_y, CUR_W, CUR_H, &cur_bg[0][0]);',
              'gfx_snapshot_rgb(cur_x, cur_y, CUR_W, CUR_H, &cur_bg[0][0]);', 1)

s = s.replace('#define TITLE_H      20', '#define TITLE_H      15', 1)
s = s.replace('#define TASKBAR_H    24', '#define TASKBAR_H    16', 1)
s = s.replace('#define LIST_ROW     16', '#define LIST_ROW     12', 1)

write(p, s)
print('cde.c: cursor raw + chrome back to 320x240 sizes')

# ---- 6. dmain.c: icon grid back to 320x240 layout --------------------------
p = 'extapp/dmain.c'
s = read(p)
s = s.replace('api->cde_desk_icon(8 + col * 112, y,', 'api->cde_desk_icon(6 + col * 92, y,', 1)
s = s.replace('y += 52;', 'y += 42;', 1)
s = s.replace('if (y > 380) { y = 8; col++; }', 'if (y > 190) { y = 4; col++; }', 1)
write(p, s)
print('dmain.c: icon grid back to 320x240')
