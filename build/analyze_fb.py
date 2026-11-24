# analyze_fb.py - pmemsave mode 13h buffer and report non-background colors per band.
import socket, time
from collections import Counter

MON = ('127.0.0.1', 4444)
DUMP = r"I:\Files\CatOS-grub\build\gfx.dump"
BG = 8

s = socket.create_connection(MON, timeout=5)
f = s.makefile('rwb', buffering=0)
def mon(cmd, wait=0.3):
    f.write((cmd + '\n').encode()); time.sleep(wait)

mon('pmemsave 0xA0000 64000 ' + DUMP.replace('\\', '/'), 0.5)
data = open(DUMP, 'rb').read(64000)

# name: (y0,y1, x0,x1)
bands = {
    'title text y30-38': (30, 39, 0, 320),
    'strips y42-51': (42, 52, 0, 320),
    'line1 yellow (20,70)-(130,130)': (70, 131, 20, 131),
    'line2 cyan (130,70)-(20,130)': (70, 131, 20, 131),
    'rect outline red x170-219 y70-109': (70, 110, 170, 220),
    'green fill x232-281 y70-109': (70, 110, 232, 282),
    'circle magenta cx55 cy120 r18': (102, 139, 37, 74),
    'fill circle blue cx120 cy120 r14': (106, 135, 106, 135),
    'pixel row yellow y124 x170-281': (124, 125, 170, 282),
    'readout bar y150-166': (150, 167, 12, 222),
}
for name, (y0, y1, x0, x1) in bands.items():
    c = Counter()
    for y in range(y0, y1):
        for x in range(x0, x1):
            c[data[y * 320 + x]] += 1
    nonbg = [(k, v) for k, v in sorted(c.items()) if k != BG]
    print(name, '->', nonbg)
s.close()
