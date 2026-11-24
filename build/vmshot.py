# vmshot.py - grab a host window (the VMware guest display) as a PNG.
#
#   python vmshot.py <out.png> [window-title-substring]
#
# Used to validate the graphics mode on a real VMware guest: the software
# renderer there cannot be reproduced under QEMU, so the only ground truth
# is what VMware puts on the host screen.
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import zlib

u = ctypes.windll.user32
gdi = ctypes.windll.gdi32
u.SetProcessDPIAware()

OUT = sys.argv[1] if len(sys.argv) > 1 else 'build/vmshot.png'
TITLE = sys.argv[2] if len(sys.argv) > 2 else 'VMware'


def find_windows(substr):
    hits = []
    proc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(hwnd, _lp):
        n = u.GetWindowTextLengthW(hwnd)
        if n:
            buf = ctypes.create_unicode_buffer(n + 1)
            u.GetWindowTextW(hwnd, buf, n + 1)
            if substr.lower() in buf.value.lower() and u.IsWindowVisible(hwnd):
                hits.append((hwnd, buf.value))
        return True

    u.EnumWindows(proc(cb), 0)
    return hits


def grab(x, y, w, h):
    hdc = u.GetDC(0)
    mem = gdi.CreateCompatibleDC(hdc)
    bmp = gdi.CreateCompatibleBitmap(hdc, w, h)
    gdi.SelectObject(mem, bmp)
    gdi.BitBlt(mem, 0, 0, w, h, hdc, x, y, 0x00CC0020)

    class BMI(ctypes.Structure):
        _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG),
                    ('biHeight', wt.LONG), ('biPlanes', wt.WORD),
                    ('biBitCount', wt.WORD), ('biCompression', wt.DWORD),
                    ('biSizeImage', wt.DWORD), ('biXPelsPerMeter', wt.LONG),
                    ('biYPelsPerMeter', wt.LONG), ('biClrUsed', wt.DWORD),
                    ('biClrImportant', wt.DWORD)]

    bmi = BMI()
    bmi.biSize = 40
    bmi.biWidth = w
    bmi.biHeight = -h
    bmi.biPlanes = 1
    bmi.biBitCount = 32
    buf = (ctypes.c_ubyte * (w * h * 4))()
    gdi.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bmi), 0)
    gdi.DeleteObject(bmp)
    gdi.DeleteDC(mem)
    u.ReleaseDC(0, hdc)
    return bytes(buf)


def to_png(path, w, h, bgra):
    rows = []
    for yy in range(h):
        base = yy * w * 4
        row = bytearray([0])
        for xx in range(w):
            i = base + xx * 4
            row += bytes((bgra[i + 2], bgra[i + 1], bgra[i]))
        rows.append(bytes(row))
    raw = b''.join(rows)

    def chunk(tag, payload):
        return (struct.pack('>I', len(payload)) + tag + payload +
                struct.pack('>I', zlib.crc32(tag + payload) & 0xFFFFFFFF))

    png = b'\x89PNG\r\n\x1a\n'
    png += chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6))
    png += chunk(b'IEND', b'')
    open(path, 'wb').write(png)


if __name__ == '__main__':
    wins = find_windows(TITLE)
    print('windows:', [(hex(h), t) for h, t in wins][:5])
    if not wins:
        sys.exit('no window matching ' + TITLE)
    # a modal hint dialog has the same title prefix - take the biggest one
    best = None
    for hwnd, title in wins:
        r = wt.RECT()
        u.GetWindowRect(hwnd, ctypes.byref(r))
        area = (r.right - r.left) * (r.bottom - r.top)
        if best is None or area > best[0]:
            best = (area, hwnd, title, r)
    _area, hwnd, title, r = best
    u.SetForegroundWindow(hwnd)
    w, h = r.right - r.left, r.bottom - r.top
    print('rect', r.left, r.top, w, h, 'title', title)
    to_png(OUT, w, h, grab(r.left, r.top, w, h))
    print('wrote', OUT)
