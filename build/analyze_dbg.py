import struct

with open(r'K:\Files\CatOS-grub\build\v_edit_dbg.ppm', 'rb') as f:
    data = f.read()

# Header: magic, width height, maxval — each terminated by whitespace
idx = 0
def next_token():
    global idx
    while idx < len(data) and data[idx] in b' \t\r\n':
        idx += 1
    start = idx
    while idx < len(data) and data[idx] not in b' \t\r\n':
        idx += 1
    return data[start:idx]

magic = next_token()
w = int(next_token())
h = int(next_token())
maxv = int(next_token())
# skip one whitespace byte after maxval
while idx < len(data) and data[idx] in b' \t\r\n':
    idx += 1
pix = data[idx:]
print('magic', magic, 'size', w, 'x', h, 'maxv', maxv, 'payload', len(pix))

# Sample colors: count non-black, and distinct colors
n = w * h
nonblack = 0
colors = {}
for i in range(0, n * 3, 3):
    r, g, b = pix[i], pix[i+1], pix[i+2]
    if r or g or b:
        nonblack += 1
        key = (r, g, b)
        colors[key] = colors.get(key, 0) + 1

print('nonblack pixels:', nonblack, '/', n)
top = sorted(colors.items(), key=lambda kv: -kv[1])[:8]
print('top colors:', top)

# Try to reconstruct text rows: for text mode, characters are 8x16, screen 80x25
# Just print a coarse ASCII map of which cells have content
if w == 720 and h == 400:
    # 80 cols x 25 rows at 9x16 per char
    for row in range(25):
        line = ''
        for col in range(80):
            x0, y0 = col * 9, row * 16
            lit = False
            for yy in range(y0, min(y0 + 16, h), 4):
                for xx in range(x0, min(x0 + 9, w), 2):
                    off = (yy * w + xx) * 3
                    if pix[off] or pix[off+1] or pix[off+2]:
                        lit = True
                        break
                if lit:
                    break
            line += '#' if lit else ' '
        print('%02d|%s|' % (row, line))
else:
    print('unexpected resolution for text map')
