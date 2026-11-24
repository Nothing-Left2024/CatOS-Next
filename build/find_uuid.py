import struct
B = 2048
img = open(r'K:\Files\CatOS-grub\build\sgd_eltorito.img', 'rb').read()
# GRUB uuid format: YYYY-MM-DD-HH-MM-SS
import re
for pat in [b'2024', b'2023', b'2022', b'2020', b'-06', b'-07']:
    pos = img.find(pat)
    print('boot img %r at %d' % (pat, pos))
# search date-like strings
for m in re.finditer(rb'\d{4}-\d{2}-\d{2}', img):
    print('date-like:', m.group(), 'at', m.start())
# also search whole sgd.iso? and catos_work boot image is same file
w = open(r'K:\Files\CatOS-grub\build\catos_work.iso', 'rb').read()
print('--- catos_work search ---')
for m in re.finditer(rb'\d{4}-\d{2}-\d{2}', w):
    s = max(0, m.start()-40)
    print('date-like:', m.group(), 'at', m.start(), 'ctx:', w[s:m.start()+20])
