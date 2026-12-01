#!/usr/bin/env python3
"""Shrink a PNG for review, without Pillow.

QEMU's `screendump` writes 640x480 32-bit PNGs (~750 KB), which is too large
to attach to a conversation.  This decodes the PNG with zlib, applies the
per-scanline filters, nearest-neighbour downsamples and re-encodes as 8-bit
RGB.  Only what QEMU emits is supported: bit depth 8, colour type 2 or 6.
"""
import struct
import sys
import zlib


def read_png(path):
    data = open(path, 'rb').read()
    assert data[:8] == b'\x89PNG\r\n\x1a\n', 'not a PNG'
    pos, idat = 8, b''
    w = h = depth = ctype = 0
    while pos < len(data):
        (ln,) = struct.unpack('>I', data[pos:pos + 4])
        typ = data[pos + 4:pos + 8]
        body = data[pos + 8:pos + 8 + ln]
        if typ == b'IHDR':
            w, h, depth, ctype = struct.unpack('>IIBB', body[:10])
        elif typ == b'IDAT':
            idat += body
        elif typ == b'IEND':
            break
        pos += 12 + ln

    bpp = 4 if ctype == 6 else 3
    assert depth == 8, 'only 8-bit PNG supported (got %d)' % depth
    stride = w * bpp
    raw = zlib.decompress(idat)
    out = bytearray(h * stride)
    prev = bytearray(stride)
    p = 0
    for y in range(h):
        f = raw[p]
        p += 1
        line = bytearray(raw[p:p + stride])
        p += stride
        if f == 1:
            for i in range(bpp, stride):
                line[i] = (line[i] + line[i - bpp]) & 0xFF
        elif f == 2:
            for i in range(stride):
                line[i] = (line[i] + prev[i]) & 0xFF
        elif f == 3:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                line[i] = (line[i] + ((a + prev[i]) >> 1)) & 0xFF
        elif f == 4:
            for i in range(stride):
                a = line[i - bpp] if i >= bpp else 0
                b = prev[i]
                c = prev[i - bpp] if i >= bpp else 0
                pa, pb, pc = abs(b - c), abs(a - c), abs(a + b - 2 * c)
                pr = a if (pa <= pb and pa <= pc) else (b if pb <= pc else c)
                line[i] = (line[i] + pr) & 0xFF
        out[y * stride:(y + 1) * stride] = line
        prev = line
    return w, h, bpp, bytes(out)


def write_png(path, w, h, rgb):
    def chunk(tag, body):
        return (struct.pack('>I', len(body)) + tag + body +
                struct.pack('>I', zlib.crc32(tag + body) & 0xFFFFFFFF))

    raw = b''.join(b'\x00' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    png = (b'\x89PNG\r\n\x1a\n'
           + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
           + chunk(b'IDAT', zlib.compress(raw, 9))
           + chunk(b'IEND', b''))
    open(path, 'wb').write(png)


def read_ppm(path):
    """QEMU's screendump writes binary PPM (P6) regardless of the extension."""
    f = open(path, 'rb')
    magic = f.readline().strip()
    assert magic == b'P6', 'not a binary PPM'
    line = f.readline()
    while line.startswith(b'#'):
        line = f.readline()
    w, h = (int(x) for x in line.split())
    maxv = int(f.readline())
    assert maxv == 255, 'only 8-bit PPM supported'
    return w, h, 3, f.read()


def read_image(path):
    with open(path, 'rb') as f:
        head = f.read(8)
    if head.startswith(b'\x89PNG'):
        return read_png(path)
    return read_ppm(path)


def shrink(src, dst, tw=320, th=200):
    w, h, bpp, pix = read_image(src)
    out = bytearray(tw * th * 3)
    for y in range(th):
        sy = min(h - 1, y * h // th)
        row = sy * w * bpp
        for x in range(tw):
            sx = min(w - 1, x * w // tw)
            i = row + sx * bpp
            o = (y * tw + x) * 3
            out[o] = pix[i]
            out[o + 1] = pix[i + 1]
            out[o + 2] = pix[i + 2]
    write_png(dst, tw, th, bytes(out))
    print('%s %dx%d -> %s %dx%d (%d bytes)' % (src, w, h, dst, tw, th,
                                               len(open(dst, 'rb').read())))


if __name__ == '__main__':
    shrink(sys.argv[1], sys.argv[2],
           int(sys.argv[3]) if len(sys.argv) > 3 else 320,
           int(sys.argv[4]) if len(sys.argv) > 4 else 200)
