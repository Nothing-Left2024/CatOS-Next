"""font_lab.py - render candidate small bitmap fonts to one enlarged PNG so we
can pick a crisp compact UI font for the CDE (instead of the 8x16 VGA font).

Candidates:
  builtin8 : current src/gfx_font.c (Consolas 9px downsample, 8x8)
  cons8/10/11/12 : Consolas TTF rendered at several sizes into 8xH cells
  vga12    : crisp 8x16 VGA plane-2 font cropped to rows 2..13
  vga10    : same, cropped + merged to 10 rows
"""
import os, re
from PIL import Image, ImageDraw, ImageFont

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)

SAMPLE = "ABCXYZ abcxyz 0123 File Edit New Open Save My Computer Terminal Editor 2026"
GLYPHS = list(range(32, 127))

# ---------------- built-in 8x8 table ----------------
src = open('src/gfx_font.c', encoding='utf-8').read()
blocks = re.findall(r'\{\s*((?:0x[0-9A-Fa-f]{2}\s*,?\s*)+)\}', src)
builtin = [[int(x, 16) for x in re.findall(r'0x([0-9A-Fa-f]{2})', b)] for b in blocks[:95]]

# ---------------- Consolas TTF -> fixed 8xH cell ----------------
FONT_PATH = r"C:\Windows\Fonts\consola.ttf"

def render_ttf(px, H, yoff, thresh=110):
    font = ImageFont.truetype(FONT_PATH, px)
    table = {}
    for ch in GLYPHS:
        img = Image.new("L", (8, H), 0)
        d = ImageDraw.Draw(img)
        d.text((0, yoff), chr(ch), fill=255, font=font)
        rows = []
        for r in range(H):
            bits = 0
            for c in range(8):
                if img.getpixel((c, r)) > thresh:
                    bits |= 1 << c
            rows.append(bits)
        table[ch] = rows
    return table, H

# ---------------- VGA 8x16 from plane-2 snapshot ----------------
fb = open('build/font.bin', 'rb').read()
# font.bin is a 512 x 32 byte plane-2 snapshot (8 wide, 32-byte slots)
def vga_glyph(ch, height=16):
    off = ch * 32
    return list(fb[off:off + height])

def vga_rows(sel):
    """sel = list of source rows or lists of rows to OR together"""
    out = []
    for ch in GLYPHS:
        g = vga_glyph(ch)
        rows = []
        for item in sel:
            if isinstance(item, (list, tuple)):
                v = 0
                for r in item:
                    v |= g[r]
                rows.append(v)
            else:
                rows.append(g[item] if 0 <= item < 16 else 0)
        out.append(rows)
    return out, len(sel)

# ---------------- candidates ----------------
cands = []
cands.append(("builtin8  (current 8x8)", {c: r for c, r in zip(GLYPHS, builtin)}, 8))
for px, H, yo in [(8, 8, -1), (10, 10, -1), (11, 10, -2), (12, 10, -2), (12, 12, -2), (13, 12, -2)]:
    t, h = render_ttf(px, H, yo)
    cands.append((f"consola{px} -> 8x{H} y{yo}", t, h))
v12, h12 = vga_rows([2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13])
cands.append(("vga8x16 crop 2..13 -> 8x12", {c: r for c, r in zip(GLYPHS, v12)}, 12))
v10, h10 = vga_rows([2, 3, [4, 5], 6, [7, 8], 9, [10, 11], 12, 13, [14, 15]])
cands.append(("vga8x16 merge -> 8x10", {c: r for c, r in zip(GLYPHS, v10)}, 10))

# ---------------- draw comparison sheet ----------------
SCALE = 3
LABEL_W = 210
text_w = c_len = len(SAMPLE) * 8 * SCALE
W = LABEL_W + text_w + 20
ROW_H = max(h for _, _, h in cands) * SCALE + 16
H = ROW_H * (len(cands) + 1) + 10
img = Image.new("RGB", (W, H), (24, 26, 30))
d = ImageDraw.Draw(img)
lbl = ImageFont.truetype(r"C:\Windows\Fonts\consola.ttf", 12)

def draw_row(name, table, hgt, y0):
    d.text((8, y0 + 3), name, fill=(180, 200, 220), font=lbl)
    x0 = LABEL_W
    for ch in SAMPLE:
        g = table.get(ord(ch), [0] * hgt)
        for r, bits in enumerate(g):
            for c in range(8):
                if bits & (1 << c):
                    px, py = x0 + c * SCALE, y0 + r * SCALE
                    d.rectangle([px, py, px + SCALE - 1, py + SCALE - 1], fill=(235, 238, 242))
        x0 += 8 * SCALE

y = 8
for name, table, hgt in cands:
    draw_row(name, table, hgt, y)
    d.line([(0, y + hgt * SCALE + 8), (W, y + hgt * SCALE + 8)], fill=(60, 64, 70))
    y += ROW_H

# header
d.text((LABEL_W, 8), "sample: " + SAMPLE[:46], fill=(140, 220, 160), font=lbl)
out = 'build/font_cmp.png'
img.save(out)
print('wrote', out, img.size, 'candidates', len(cands))
print('vga A glyph 16 rows:', [hex(x) for x in vga_glyph(65)])
