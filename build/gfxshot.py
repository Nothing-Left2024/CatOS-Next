# gfxshot.py - capture the mode 13h framebuffer (0xA0000, 320x200) over the
# QEMU monitor and decode it with the 16-color palette the CDE core programs
# into the VGA DAC.  Usage:
#   python gfxshot.py shot <out.jpg>
#   python gfxshot.py type <text>          # type a shell command, press Enter
#   python gfxshot.py shellshot <out.txt>  # dump text console 0xB8000
import socket, sys, time
from PIL import Image

MON = ('127.0.0.1', 4444)
DUMP = r"I:\Files\CatOS-grub\build\gfx.dump"

# matches pal16[] in src/gfx.c (6-bit DAC channels, 0..63)
PAL6 = [
    ( 0,  0,  0), ( 0,  0, 42), ( 0, 42,  0), ( 0, 42, 42),
    (42,  0,  0), (42,  0, 42), (42, 21,  0), (42, 42, 42),
    (21, 21, 21), ( 0,  0, 63), ( 0, 63,  0), ( 0, 63, 63),
    (63,  0,  0), (63,  0, 63), (63, 63,  0), (63, 63, 63),
]
PAL = [(r * 255 // 63, g * 255 // 63, b * 255 // 63) for r, g, b in PAL6]

s = socket.create_connection(MON, timeout=5)
f = s.makefile('rwb', buffering=0)

def mon(cmd, wait=0.2):
    f.write((cmd + '\n').encode())
    time.sleep(wait)

KEYMAP = {' ': 'spc', '.': 'dot', '/': 'slash', '-': 'minus', '=': 'equal',
          ',': 'comma', ':': 'shift-semicolon', '_': 'shift-minus',
          '?': 'shift-slash', '+': 'shift-equal', '*': 'shift-8'}

def send_line(line, delay=0.12):
    for ch in line:
        k = KEYMAP.get(ch, ch)
        mon('sendkey ' + k, delay)
    mon('sendkey ret', 0.35)

def shot_gfx(out):
    mon('pmemsave 0xA0000 64000 ' + DUMP.replace('\\', '/'), 0.4)
    data = open(DUMP, 'rb').read(64000)
    img = Image.new('RGB', (320, 200))
    px = img.load()
    for y in range(200):
        for x in range(320):
            v = data[y * 320 + x]
            px[x, y] = PAL[v & 15] if v < 256 else (0, 0, 0)
    img = img.resize((640, 400), Image.NEAREST)
    img.convert('RGB').save(out, quality=92)
    print('saved', out)

def shot_text(out):
    mon('pmemsave 0xB8000 4000 ' + DUMP.replace('\\', '/').replace('gfx.dump', 'text.dump'), 0.3)
    data = open(r"I:\Files\CatOS-grub\build\text.dump", 'rb').read(4000)
    lines = []
    for r in range(25):
        row = ''
        for c in range(80):
            ch = data[(r * 80 + c) * 2]
            row += chr(ch) if 32 <= ch < 127 else ' '
        lines.append(row.rstrip())
    open(out, 'w', encoding='utf-8').write('\n'.join(lines))
    print('saved', out)

args = sys.argv[1:]
if args and args[0] == 'shot':
    shot_gfx(args[1])
elif args and args[0] == 'type':
    send_line(' '.join(args[1:]))
elif args and args[0] == 'esc':
    mon('sendkey esc', 0.3)
elif args and args[0] == 'key':
    mon('sendkey ' + args[1], 0.2)
elif args and args[0] == 'shellshot':
    shot_text(args[1])
s.close()
