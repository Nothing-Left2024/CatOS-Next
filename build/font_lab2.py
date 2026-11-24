"""font_lab2.py - final small-font candidates, with descenders and correct bit order."""
import os, re
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
SAMPLE = "ABC abc 0123 gypqj Filing Edit New Open Save My Computer 2026"
GLYPHS = list(range(32, 127))

fb = open('build/font.bin', 'rb').read()

def rev8(b):
    b = ((b >> 4) | (b << 4)) & 0xFF
    b = (((b & 0xCC) >> 2) | ((b & 0x33) << 2)) & 0xFF
    b = (((b & 0xAA) >> 1) | ((b & 0x55) << 1)) & 0xFF
    return b

def vga(ch):
    return [rev8(x) for x in fb[ch * 32: ch * 32 + 16]]

def crop(sel):
    """sel: list of ints (single rows) or tuples (rows to OR)"""
    out = {}
    for ch in GLYPHS:
        g = vga(ch)
        rows = []
        for s in sel:
            if isinstance(s, (tuple, list)):
                v = 0
                for r in s:
                    if 0 <= r < 16:
                        v |= g[r]
                rows.append(v)
            else:
                rows.append(g[s] if 0 <= s < 16 else 0)
        out[ch] = rows
    return out, len(sel)

def ttf(path, px, H, yoff, thresh=105, center=False):
    font = ImageFont.truetype(path, px)
    out = {}
    for ch in GLYPHS:
        img = Image.new("L", (8, H), 0)
        d = ImageDraw.Draw(img)
        if center:
            bb = d.textbbox((0, 0), chr(ch), font=font)
            x = (8 - (bb[2] - bb[0])) // 2 - bb[0]
        else:
            x = 0
        d.text((x, yoff), chr(ch), fill=255, font=font)
        rows = []
        for r in range(H):
            v = 0
            for c in range(8):
                if img.getpixel((c, r)) > thresh:
                    v |= 1 << c
            rows.append(v)
        out[ch] = rows
    return out, H

cands = []
a, h = crop(list(range(16)))
cands.append(("A  VGA 8x16  (CURRENT)", a, h))
a, h = crop(list(range(2, 14)))
cands.append(("B  VGA crop 2..13  = 8x12", a, h))
a, h = crop(list(range(2, 15)))
cands.append(("C  VGA crop 2..14  = 8x13", a, h))
a, h = crop([2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, (13, 14, 15)])
cands.append(("D  VGA 2..12 + desc -> 8x12", a, h))
a, h = crop([2, 3, 4, 5, 6, 7, 8, 9, 10, 11, (12, 13), (14, 15)])
cands.append(("E  VGA merge -> 8x12", a, h))
for name, path, px, H, yo, ctr in [
    ("F  Consolas 12 -> 8x12", r"C:\Windows\Fonts\consola.ttf", 12, 12, -2, False),
    ("G  Lucida 12 -> 8x12", r"C:\Windows\Fonts\lucon.ttf", 12, 12, -2, False),
    ("H  SegoeUI 12 -> 8x12", r"C:\Windows\Fonts\segoeui.ttf", 12, 12, -2, True),
    ("I  Arial 12 -> 8x12", r"C:\Windows\Fonts\arial.ttf", 12, 12, -2, True),
]:
    try:
        a, h = ttf(path, px, H, yo, center=ctr)
        cands.append((name, a, h))
    except OSError as e:
        print('skip', name, e)

SCALE = 3
LABEL_W = 232
W = LABEL_W + len(SAMPLE) * 8 * SCALE + 20
ROW_H = 16 * SCALE + 16
H = ROW_H * (len(cands) + 1) + 12
img = Image.new("RGB", (W, H), (22, 24, 28))
d = ImageDraw.Draw(img)
lbl = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 12)

y = 8
for name, table, hgt in cands:
    d.text((8, y + 4), name, fill=(180, 200, 220), font=lbl)
    x = LABEL_W
    for ch in SAMPLE:
        g = table.get(ord(ch), [0] * hgt)
        for r, bits in enumerate(g):
            for c in range(8):
                if bits & (1 << c):
                    d.rectangle([x + c * SCALE, y + r * SCALE,
                                 x + c * SCALE + SCALE - 1, y + r * SCALE + SCALE - 1],
                                fill=(236, 240, 244))
        x += 8 * SCALE
    d.line([(0, y + hgt * SCALE + 8), (W, y + hgt * SCALE + 8)], fill=(58, 62, 68))
    y += ROW_H

img.save('build/font_cmp2.png')
print('wrote build/font_cmp2.png', img.size, len(cands), 'candidates')
