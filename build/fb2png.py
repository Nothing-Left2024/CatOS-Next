# fb2png.py - dump the VGA mode-13h framebuffer via the QEMU monitor and
# save it as a PNG so the actual desktop can be inspected visually.
#
#   python fb2png.py <out.png> [dump.bin]
import socket, struct, sys, time, zlib

MON = ('127.0.0.1', 4444)
OUT = sys.argv[1] if len(sys.argv) > 1 else 'build/fb.png'
DUMP = sys.argv[2] if len(sys.argv) > 2 else 'build/fb.dump'

# the 16 EGA colours gfx.c loads into DAC 0..15 (6-bit -> 8-bit)
PAL16 = [
    (0, 0, 0), (0, 0, 42), (0, 42, 0), (0, 42, 42),
    (42, 0, 0), (42, 0, 42), (42, 21, 0), (42, 42, 42),
    (21, 21, 21), (0, 0, 63), (0, 63, 0), (0, 63, 63),
    (63, 0, 0), (63, 0, 63), (63, 63, 0), (63, 63, 63),
]
pal = [(r * 255 // 63, g * 255 // 63, b * 255 // 63) for r, g, b in PAL16]

s = socket.create_connection(MON, timeout=5)
f = s.makefile('rwb', buffering=0)
f.write(('pmemsave 0xA0000 64000 ' + DUMP.replace('\\', '/') + '\n').encode())
time.sleep(0.7)
s.close()

data = open(DUMP, 'rb').read(64000)

W, H = 320, 200
rows = []
for y in range(H):
    line = bytearray([0])                     # PNG filter type 0
    for x in range(W):
        i = data[y * W + x]
        if i < 16:
            line += bytes(pal[i])
        else:
            line += bytes([i, i, i])          # unexpected index: show as grey
    rows.append(bytes(line))
raw = b''.join(rows)


def chunk(tag, payload):
    return (struct.pack('>I', len(payload)) + tag + payload +
            struct.pack('>I', zlib.crc32(tag + payload) & 0xFFFFFFFF))


png = b'\x89PNG\r\n\x1a\n'
png += chunk(b'IHDR', struct.pack('>IIBBBBB', W, H, 8, 2, 0, 0, 0))
png += chunk(b'IDAT', zlib.compress(raw, 9))
png += chunk(b'IEND', b'')
open(OUT, 'wb').write(png)

hist = {}
for b in data:
    hist[b] = hist.get(b, 0) + 1
print('wrote', OUT, 'colors:', sorted(hist.items(), key=lambda kv: -kv[1])[:8])
