#!/usr/bin/env python3
"""vnckey.py - drive a VMware guest over its built-in VNC server.

    python build/vnckey.py shot out.png
    python build/vnckey.py type "desktop"    [--enter]
    python build/vnckey.py key esc

VMware exposes RemoteDisplay.vnc when the .vmx sets
    RemoteDisplay.vnc.enabled = "TRUE"
    RemoteDisplay.vnc.port    = "5902"
which gives us the guest's real scanout *and* lets us inject PS/2 keys --
exactly what the user sees on their screen, unlike QEMU screendumps.
"""
import socket
import struct
import sys
import time
import zlib

HOST, PORT = '127.0.0.1', 5902

KEYSYMS = {
    ' ': 0x20, '\n': 0xFF0D, '\r': 0xFF0D, '\t': 0xFF09,
    'esc': 0xFF1B, 'enter': 0xFF0D, 'backspace': 0xFF08,
}

MODS = {'_': ('shift', 0x2D), '~': ('shift', 0x7E)}


def keysym(ch):
    if ch in KEYSYMS:
        return KEYSYMS[ch]
    if 'a' <= ch <= 'z' or 'A' <= ch <= 'Z':
        return ord(ch.lower())
    if '0' <= ch <= '9':
        return ord(ch)
    special = {'/': 0x2F, '.': 0x2E, '-': 0x2D, ';': 0x3B, ':': 0x3A,
               ',': 0x2C, '=': 0x3D, '_': 0x5F}
    return special.get(ch, ord(ch))


class VNC:
    def __init__(self):
        self.s = socket.create_connection((HOST, PORT), timeout=10)
        self.f = self.s.makefile('rwb', buffering=0)
        self._handshake()

    def _read(self, n):
        b = b''
        while len(b) < n:
            d = self.s.recv(n - len(b))
            if not d:
                raise IOError('vnc closed')
            b += d
        return b

    def _handshake(self):
        ver = self._read(12)
        self.f.write(b'RFB 003.003\n')
        sectype = struct.unpack('>I', self._read(4))[0]
        if sectype == 2:
            raise RuntimeError('vnc password required')
        if sectype != 1:
            raise RuntimeError('vnc security type %d' % sectype)
        self.f.write(b'\x01')                       # shared desktop
        self.w, self.h = struct.unpack('>HH', self._read(4))
        pf = self._read(16)
        namelen = struct.unpack('>I', self._read(4))[0]
        self._read(namelen)
        # ask for 32bpp truecolour, little endian, BGRX
        self.f.write(b'\x00' + b'\x00' * 3 + struct.pack(
            '>BBBBHHHBBBxxx', 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
        self.f.write(struct.pack('>BxH', 2, 1) + struct.pack('>i', 0))

    def shot(self, path):
        self.f.write(struct.pack('>BBHHHH', 3, 0, 0, 0, self.w, self.h))
        while True:
            t = self._read(1)[0]
            if t == 0:
                self._read(1)
                n = struct.unpack('>H', self._read(2))[0]
                img = bytearray(self.w * self.h * 4)
                for _ in range(n):
                    x, y, w, h = struct.unpack('>HHHH', self._read(8))
                    data = self._read(w * h * 4)
                    for row in range(h):
                        off = ((y + row) * self.w + x) * 4
                        img[off:off + w * 4] = data[row * w * 4:(row + 1) * w * 4]
                write_png(path, self.w, self.h, img)
                return path
            elif t == 1:                        # SetColourMapEntries
                self._read(1)
                _, first, num = struct.unpack('>xHH', self._read(5))
                self._read(6 * num)
            elif t == 2:                        # Bell
                pass
            elif t == 3:                        # ServerCutText
                self._read(3)
                n = struct.unpack('>I', self._read(4))[0]
                self._read(n)

    def _key(self, sym, down):
        self.f.write(struct.pack('>BBxxI', 4, 1 if down else 0, sym))
        time.sleep(0.02)

    def tap(self, sym, shift=False):
        sh = 0xFFE1
        if shift:
            self._key(sh, True)
        self._key(sym, True)
        self._key(sym, False)
        if shift:
            self._key(sh, False)

    def type(self, text):
        for ch in text:
            shift = ch.isupper() or ch in '_:~'
            self.tap(keysym(ch), shift)


def write_png(path, w, h, rgba_bgra):
    raw = bytearray()
    for y in range(h):
        raw.append(0)
        row = rgba_bgra[y * w * 4:(y + 1) * w * 4]
        for x in range(w):
            b, g, r = row[x * 4], row[x * 4 + 1], row[x * 4 + 2]
            raw += bytes((r, g, b))
    def chunk(tag, data):
        c = struct.pack('>I', len(data)) + tag + data
        return c + struct.pack('>I', zlib.crc32(tag + data) & 0xFFFFFFFF)
    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(bytes(raw), 6))
    png += chunk(b'IEND', b'')
    open(path, 'wb').write(png)


def main():
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'shot'
    v = VNC()
    if cmd == 'shot':
        print(v.shot(sys.argv[2] if len(sys.argv) > 2 else 'build/vnc.png'))
    elif cmd == 'type':
        v.type(sys.argv[2])
        if '--enter' in sys.argv:
            v.tap(0xFF0D)
    elif cmd == 'key':
        v.tap(keysym(sys.argv[2]) if sys.argv[2] not in KEYSYMS else KEYSYMS[sys.argv[2]])


if __name__ == '__main__':
    main()
