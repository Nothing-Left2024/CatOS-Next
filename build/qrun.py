#!/usr/bin/env python3
"""qrun.py - boot CatOS, run one command, dump serial + screen text.

Usage: python build/qrun.py "run /bin/hello.ce" [wait_seconds]
       python build/qrun.py --stop
       python build/qrun.py --screen          (dump the screen only)
"""
import os
import re
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r'F:\Tools\qemu\qemu-system-i386.exe'
MON = ('127.0.0.1', 4444)
SERIAL = os.path.join(ROOT, 'build', 'serial.log')
DETACHED = 0x00000008

KEYMAP = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus', '_': 'shift-minus',
          ':': 'shift-semicolon', ';': 'semicolon', '=': 'equal', ',': 'comma',
          # shell syntax needs these; without them `echo $HOME` and
          # `export FOO=bar` silently lose characters in tests
          '$': 'shift-4', '!': 'shift-1', '?': 'shift-slash',
          '"': 'shift-apostrophe', "'": 'apostrophe', '#': 'shift-3',
          '*': 'shift-8', '(': 'shift-9', ')': 'shift-0',
          '~': 'shift-grave', '|': 'shift-backslash', '+': 'shift-equal',
          '\\': 'backslash', '[': 'bracket_left', ']': 'bracket_right',
          '&': 'shift-7'}

# Uppercase letters must be injected as shift+lowercase; passing "F" to
# QEMU's sendkey does nothing at all.
for _c in 'ABCDEFGHIJKLMNOPQRSTUVWXYZ':
    KEYMAP[_c] = 'shift-' + _c.lower()


def stop():
    for img in ('qemu-system-i386.exe', 'qemu-system-x86_64.exe'):
        subprocess.run(['taskkill', '/F', '/IM', img], capture_output=True)
    time.sleep(1)


def _disk_args():
    """Default: the vhdx on the legacy IDE controller.  QRUN_DRIVE can
    replace that entirely, e.g. to put the same image behind AHCI:
      QRUN_DRIVE='-drive id=hd0,file=...,if=none -device ide-hd,drive=hd0,bus=ahci.0'
    """
    if os.environ.get('QRUN_NO_DISK'):
        return []          # diskless boot: the kernel builds a RAM disk (live)
    d = os.environ.get('QRUN_DRIVE')
    if d:
        return d.split()
    return ['-drive', 'file=' + os.path.join(ROOT, 'disk.vhdx') + ',format=vhdx,if=ide']


def start():
    extra = os.environ.get('QRUN_EXTRA', '').split()
    qemu = os.environ.get('QRUN_QEMU') or QEMU
    if os.environ.get('QRUN_ISO'):
        args = [qemu, '-m', os.environ.get('QRUN_MEM', '256'),
                '-display', 'none',
                '-serial', 'file:' + SERIAL,
                '-monitor', 'tcp:127.0.0.1:4444,server,nowait',
                '-no-reboot', '-boot', 'order=d',
                '-cdrom', os.environ.get('QRUN_IMAGE') or os.path.join(ROOT, 'dev.iso'),
                '-netdev', 'user,id=n0', '-device', 'pcnet,netdev=n0'] + extra + _disk_args()
        subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                         creationflags=DETACHED, close_fds=True)
        return
    args = [qemu, '-kernel', os.path.join(ROOT, 'build', 'kernel.bin'),
            '-m', os.environ.get('QRUN_MEM', '256'), '-display', 'none',
            '-serial', 'file:' + SERIAL,
            '-monitor', 'tcp:127.0.0.1:4444,server,nowait',
            '-no-reboot',
            '-cdrom', os.path.join(ROOT, 'catos.iso'),
            '-netdev', 'user,id=n0',
            '-device', 'pcnet,netdev=n0'] + extra + _disk_args()
    subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
                     creationflags=DETACHED, close_fds=True)


def mon(cmds, wait=0.22, capture=False):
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
    else:
        time.sleep(0.12)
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
        time.sleep(0.5)
    return False


def type_cmd(cmd):
    for ch in cmd:
        mon([f'sendkey {KEYMAP.get(ch, ch)}'], 0.22)
    mon(['sendkey ret'], 0.22)


def read_screen():
    data = bytearray()
    for off in range(0, 4000, 400):
        txt = mon([f'xp /400bx 0x{0xb8000 + off:x}'], 0.18, capture=True)
        for line in txt.splitlines():
            m = re.match(r'^[0-9a-f]{8}:\s*(.*)$', line.strip())
            if not m:
                continue
            for tok in m.group(1).split():
                if tok.startswith('0x'):
                    try:
                        data.append(int(tok, 16) & 0xFF)
                    except ValueError:
                        pass
    rows = []
    for y in range(25):
        chars = []
        for x in range(80):
            i = (y * 80 + x) * 2
            c = data[i] if i < len(data) else 0x20
            chars.append(chr(c) if 32 <= c < 127 else ' ')
        row = ''.join(chars).rstrip()
        if row:
            rows.append(row)
    return '\n'.join(rows)


def main():
    if len(sys.argv) > 1 and sys.argv[1] == '--stop':
        stop()
        return
    if len(sys.argv) > 1 and sys.argv[1] == '--screen':
        print(read_screen())
        return
    cmd = sys.argv[1] if len(sys.argv) > 1 else ''
    wait = float(sys.argv[2]) if len(sys.argv) > 2 else 3.0
    stop()
    try:
        try:
            with open(SERIAL, 'wb'):
                pass
        except OSError:
            pass
    except OSError:
        pass
    start()
    if not wait_prompt():
        print('BOOT TIMEOUT')
    else:
        if cmd:
            for part in cmd.split(';'):
                part = part.strip()
                if part:
                    type_cmd(part)
                    time.sleep(1.0)
        time.sleep(wait)
    print('===== screen =====')
    print(read_screen())
    print('===== serial (tail) =====')
    try:
        with open(SERIAL, 'r', errors='replace') as fh:
            print(fh.read()[-2500:])
    except OSError:
        print('no serial log')


if __name__ == '__main__':
    main()
