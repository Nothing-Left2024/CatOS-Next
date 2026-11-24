data = open(r'K:\Files\CatOS-grub\build\vga.dump','rb').read()
# 80x25 text mode: 2 bytes per char (attr, char) -- actually VGA: char, attr per cell
# 0xb8000 layout: [char][attr] per cell, 80*25 cells = 4000 bytes
lines = []
for y in range(25):
    row = ''
    for x in range(80):
        i = (y * 80 + x) * 2
        if i + 1 < len(data):
            ch = data[i]
            row += chr(ch) if 32 <= ch < 127 else ' '
    lines.append(row.rstrip())
print('\n'.join(lines))
