#!/usr/bin/env python3
"""guitest.py - boot CatOS, start the desktop and drive/screenshot it.

The text-console harness (qrun.py) cannot see a 320x200 graphics screen, so
this one uses the QEMU monitor: `screendump` for pictures, `mouse_move` /
`mouse_button` for clicks and `sendkey` for typing.

usage: python build/guitest.py [--iso] "<command>" [wait]
   the command is typed at the shell prompt (default: desktop)
   a screenshot is written to build/shot1.png ... and printed as paths
"""
import os
import re
import socket
import struct
import subprocess
import sys
import time
import zlib

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r'F:\Tools\qemu\qemu-system-i386.exe'
MON = ('127.0.0.1', 4444)
SERIAL = os.path.join(ROOT, 'build', 'serial.log')
DETACHED = 0x00000008

KEYMAP = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus', '_': 'shift-minus',
          ':': 'shift-semicolon', ';': 'semicolon', '=': 'equal', ',': 'comma'}


def stop():
    subprocess.run(['taskkill', '/F', '/IM', 'qemu-system-i386.exe'],
                   capture_output=True)
    time.sleep(1)


def start(use_iso):
    serial = 'file:' + SERIAL
    common = [QEMU, '-m', os.environ.get('QRUN_MEM', '256'), '-display', 'none',
              '-serial', serial, '-monitor', 'tcp:127.0.0.1:4444,server,nowait',
              '-no-reboot', '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0']
    if use_iso:
        args = common + ['-boot', 'order=d', '-cdrom', os.path.join(ROOT, 'catos.iso'),
                         '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') +
                         ',format=vhdx,if=ide']
    else:
        args = common + ['-kernel', os.path.join(ROOT, 'build', 'kernel.bin'),
                         '-cdrom', os.path.join(ROOT, 'catos.iso'),
                         '-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') +
                         ',format=vhdx,if=ide']
    args += os.environ.get('QRUN_EXTRA', '').split()
    subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     creationflags=DETACHED, close_fds=True)


def mon(cmds, wait=0.18, capture=False):
    s = socket.create_connection(MON, timeout=5)
    f = s.makefile('rwb', buffering=0)
    out = b''
    for c in cmds:
        f.write((c + '\n').encode())
        time.sleep(wait)
    if capture:
        s.settimeout(0.5)
        try:
            while True:
                d = s.recv(65536)
                if not d:
                    break
                out += d
        except Exception:
            pass
    s.close()
    return out.decode('latin1', 'replace')


def wait_prompt(timeout=45):
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            with open(SERIAL, 'r', errors='replace') as fh:
                if '[sh] prompt' in fh.read():
                    return True
        except OSError:
            pass
        time.sleep(0.4)
    return False


def type_cmd(cmd):
    for ch in cmd:
        mon([f'sendkey {KEYMAP.get(ch, ch)}'], 0.16)
    mon(['sendkey ret'], 0.16)


def shot(name):
    """screendump -> PNG (the monitor writes PPM)."""
    ppm = os.path.join(ROOT, 'build', name + '.ppm')
    png = os.path.join(ROOT, 'build', name + '.png')
    try:
        os.remove(ppm)
    except OSError:
        pass
    mon([f'screendump {ppm}'], 0.9)
    for _ in range(20):
        if os.path.exists(ppm) and os.path.getsize(ppm) > 1000:
            break
        time.sleep(0.15)
    try:
        with open(ppm, 'rb') as f:
            data = f.read()
    except OSError:
        print('no screendump')
        return None
    if not data.startswith(b'P6'):
        print('unexpected dump')
        return None
    # parse the P6 header: magic, width height, maxval
    parts = re.split(rb'\s+', data[:64])
    w, h = int(parts[1]), int(parts[2])
    idx = data.index(b'\n255\n') + 5
    pix = data[idx:idx + w * h * 3]
    rows = b''
    for y in range(h):
        row = b'\x00' + pix[y * w * 3:(y + 1) * w * 3]
        rows += row
    def chunk(tag, body):
        return struct.pack('>I', len(body)) + tag + body + \
               struct.pack('>I', zlib.crc32(tag + body) & 0xFFFFFFFF)
    ihdr = struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)
    out = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', ihdr) + \
          chunk(b'IDAT', zlib.compress(rows, 9)) + chunk(b'IEND', b'')
    with open(png, 'wb') as f:
        f.write(out)
    print('PNG ' + png)
    return png


def key(k, times=1):
    for _ in range(times):
        mon([f'sendkey {k}'], 0.1)


def move(dx, dy):
    """PS/2 relative motion; QEMU sends one event per pixel, so keep it small."""
    step = 8
    while dx or dy:
        mx = max(-step, min(step, dx))
        my = max(-step, min(step, dy))
        mon([f'mouse_move {mx} {my}'], 0.05)
        dx -= mx
        dy -= my


def pos(x, y):
    """Absolute-ish positioning: shove the pointer into the top-left corner
    first (the driver clamps at the edge), then move to (x,y) logical."""
    move(-420, -300)
    time.sleep(0.15)
    move(x, y)
    time.sleep(0.12)


def click(button='left'):
    mon([f'mouse_button {button}'], 0.12)
    mon(['mouse_button 0'], 0.12)


def main():
    use_iso = '--iso' in sys.argv
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    cmd = args[0] if args else 'desktop'
    wait = float(args[1]) if len(args) > 1 else 4.0
    stop()
    try:
        os.remove(SERIAL)
    except OSError:
        pass
    start(use_iso)
    if not wait_prompt():
        print('BOOT TIMEOUT')
    type_cmd(cmd)
    time.sleep(wait)
    shot('shot1')
    print('===== serial (tail) =====')
    try:
        with open(SERIAL, 'r', errors='replace') as fh:
            print(fh.read()[-1200:])
    except OSError:
        print('no serial log')


if __name__ == '__main__':
    main()
