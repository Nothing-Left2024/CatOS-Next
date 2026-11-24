#!/usr/bin/env python3
"""fb_probe.py - boot CatOS, run a command, dump the raw 0xA0000 frame and
render it as a 320x200 PNG so the real framebuffer can be inspected apart
from QEMU's scanout conversion."""
import os, sys, time, subprocess, importlib.util, zlib, struct

spec = importlib.util.spec_from_file_location('q', os.path.join(os.path.dirname(__file__), 'qrun.py'))
q = importlib.util.module_from_spec(spec); spec.loader.exec_module(q)
ROOT = q.ROOT
OUT = os.path.join(ROOT, 'build')

cmd = sys.argv[1] if len(sys.argv) > 1 else 'desktop'
name = sys.argv[2] if len(sys.argv) > 2 else 'fb_raw'

# VGA standard palette, entries 0..15 plus a 6x6x6 ramp for the rest
def palette():
    pal = [(0, 0, 0), (0, 0, 168), (0, 168, 0), (0, 168, 168),
           (168, 0, 0), (168, 0, 168), (168, 84, 0), (168, 168, 168),
           (84, 84, 84), (84, 84, 255), (84, 255, 84), (84, 255, 255),
           (255, 84, 84), (255, 84, 255), (255, 255, 84), (255, 255, 255)]
    for i in range(16, 256):
        if i < 232:
            v = i - 16
            r, g, b = v // 36, (v // 6) % 6, v % 6
            pal.append((r * 51, g * 51, b * 51))
        else:
            v = (i - 232) * 11
            pal.append((v, v, v))
    return pal


def write_png(path, w, h, rgb):
    def chunk(tag, d):
        c = struct.pack('>I', len(d)) + tag + d
        return c + struct.pack('>I', zlib.crc32(tag + d) & 0xFFFFFFFF)
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        raw += rgb[y * w * 3:(y + 1) * w * 3]
    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(raw), 6))
    png += chunk(b'IEND', b'')
    open(path, 'wb').write(png)


q.stop()
try:
    os.remove(q.SERIAL)
except OSError:
    pass
args = [q.QEMU, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'), '-m', '64',
        '-display', 'none', '-serial', 'file:' + q.SERIAL,
        '-monitor', 'tcp:127.0.0.1:4444,server,nowait', '-no-reboot',
        '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0',
        '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']
subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                 creationflags=q.DETACHED, close_fds=True)
print('boot', q.wait_prompt())
q.type_cmd(cmd)
time.sleep(2.5)
q.mon([f'pmemsave 0xA0000 64000 I:/Files/CatOS-grub/build/{name}.bin'], 1.5)
time.sleep(0.3)
data = open(os.path.join(OUT, name + '.bin'), 'rb').read()
print('dump bytes', len(data))
pal = palette()
rgb = bytearray()
for i in range(320 * 200):
    c = pal[data[i]] if i < len(data) else (0, 0, 0)
    rgb += bytes(c)
write_png(os.path.join(OUT, name + '.png'), 320, 200, rgb)
print('wrote', os.path.join(OUT, name + '.png'))
q.stop()
