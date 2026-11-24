import re, sys
from PIL import Image, ImageDraw
src = open(r"I:\Files\CatOS-grub\src\gfx_font.c").read()
rows = re.findall(r"\{ (0x[0-9A-Fa-f]{2}, .*?) \}", src)
glyphs = []
for r in rows:
    glyphs.append([int(x, 16) for x in r.split(", ")])
print("glyphs:", len(glyphs))
W, H = 16, 6
img = Image.new("L", (W*10, H*10), 0)
d = ImageDraw.Draw(img)
for i, g in enumerate(glyphs):
    col, row = i % W, i // W
    for y, b in enumerate(g):
        for x in range(8):
            if b & (1 << x):
                d.point((col*10 + x, row*10 + y), fill=255)
img.save(r"I:\Files\CatOS-grub\build\font_preview.png")
print("saved")
