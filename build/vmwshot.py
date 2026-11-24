#!/usr/bin/env python3
"""vmwshot.py - grab the VMware guest window (and optionally type into it).

    python build/vmwshot.py shot out.png
    python build/vmwshot.py type "desktop" --enter
    python build/vmwshot.py key esc

The window is located by its title ("CatOS Test - VMware Workstation"), the
frame is captured with BitBlt and written as a PNG.  Typing uses
keybd_event after SetForegroundWindow, which is how a bare-metal guest
gets input without VMware Tools.
"""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
import time
import zlib

u = ctypes.windll.user32
gdi = ctypes.windll.gdi32
u.SetProcessDPIAware()

TITLE = 'CatOS Test'


def find():
    hits = []
    proc = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)

    def cb(h, _):
        n = u.GetWindowTextLengthW(h)
        if n:
            b = ctypes.create_unicode_buffer(n + 1)
            u.GetWindowTextW(h, b, n + 1)
            if TITLE.lower() in b.value.lower() and u.IsWindowVisible(h):
                hits.append(h)
        return True
    u.EnumWindows(proc(cb), 0)
    return hits[0] if hits else None


class BMI(ctypes.Structure):
    _fields_ = [('biSize', wt.DWORD), ('biWidth', wt.LONG), ('biHeight', wt.LONG),
                ('biPlanes', wt.WORD), ('biBitCount', wt.WORD),
                ('biCompression', wt.DWORD), ('biSizeImage', wt.DWORD),
                ('biXPelsPerMeter', wt.LONG), ('biYPelsPerMeter', wt.LONG),
                ('biClrUsed', wt.DWORD), ('biClrImportant', wt.DWORD)]


def shot(path, hwnd=None):
    hwnd = hwnd or find()
    if not hwnd:
        raise SystemExit('no VMware window')
    r = wt.RECT()
    u.GetWindowRect(hwnd, ctypes.byref(r))
    w, h = r.right - r.left, r.bottom - r.top
    hdc = u.GetWindowDC(hwnd)
    mdc = gdi.CreateCompatibleDC(hdc)
    bmp = gdi.CreateCompatibleBitmap(hdc, w, h)
    gdi.SelectObject(mdc, bmp)
    gdi.BitBlt(mdc, 0, 0, w, h, hdc, 0, 0, 0x00CC0020)
    bi = BMI()
    bi.biSize = 40
    bi.biWidth = w
    bi.biHeight = -h
    bi.biPlanes = 1
    bi.biBitCount = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    gdi.GetDIBits(mdc, bmp, 0, h, buf, ctypes.byref(bi), 0)
    raw = bytearray()
    d = buf.raw
    for y in range(h):
        raw.append(0)
        row = d[y * w * 4:(y + 1) * w * 4]
        for x in range(w):
            raw += bytes((row[x * 4 + 2], row[x * 4 + 1], row[x * 4]))

    def chunk(t, data):
        return struct.pack('>I', len(data)) + t + data + \
            struct.pack('>I', zlib.crc32(t + data) & 0xFFFFFFFF)
    png = b'\x89PNG\r\n\x1a\n' + \
        chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) + \
        chunk(b'IDAT', zlib.compress(bytes(raw), 6)) + chunk(b'IEND', b'')
    open(path, 'wb').write(png)
    return path


KEYEVENTF_KEYUP = 0x0002
VK = {'esc': 0x1B, 'enter': 0x0D, 'backspace': 0x08}


def focus():
    h = find()
    if not h:
        raise SystemExit('no VMware window')
    u.ShowWindow(h, 9)
    u.SetForegroundWindow(h)
    time.sleep(0.4)


def tap(vk, shift=False):
    if shift:
        u.keybd_event(0x10, 0, 0, 0)
    u.keybd_event(vk, 0, 0, 0)
    time.sleep(0.02)
    u.keybd_event(vk, 0, KEYEVENTF_KEYUP, 0)
    if shift:
        u.keybd_event(0x10, 0, KEYEVENTF_KEYUP, 0)
    time.sleep(0.03)


def type_text(s):
    for ch in s:
        if ch.isalpha():
            vk = ord(ch.upper())
            tap(vk, ch.isupper())
        elif ch.isdigit():
            tap(ord(ch))
        else:
            vk = {' ': 0x20, '/': 0xBF, '.': 0xBE, '-': 0xBD, '_': 0xBD,
                  ':': 0xBA}.get(ch)
            if vk:
                tap(vk, ch in '_:')
        time.sleep(0.02)


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else 'shot'
    if cmd == 'shot':
        print(shot(sys.argv[2] if len(sys.argv) > 2 else 'build/vmw.png'))
    elif cmd == 'type':
        focus()
        type_text(sys.argv[2])
        if '--enter' in sys.argv:
            tap(VK['enter'])
    elif cmd == 'key':
        focus()
        tap(VK.get(sys.argv[2], 0x1B))
