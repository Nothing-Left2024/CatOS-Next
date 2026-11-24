#!/usr/bin/env python3
"""test_all.py - restart QEMU for each app, run it, capture the screen.
Apps: calc (2+3, quit), hello, sysinfo, demo (space)."""
import socket, subprocess, time, os, sys

QEMU = r'F:\Tools\qemu\qemu-system-i386.exe'
ISO  = r'K:\Files\CatOS-grub\catos.iso'
DISK = r'K:\Files\CatOS-grub\disk.vhdx'

def kill_qemu():
    subprocess.run(['powershell','-NoProfile','-Command',
        'Get-Process qemu-system-i386 -ErrorAction SilentlyContinue | Stop-Process -Force'],
        capture_output=True)
    time.sleep(1.5)

def start_qemu():
    return subprocess.Popen([QEMU, '-m','64','-no-reboot','-no-shutdown',
        '-cdrom',ISO,'-drive',f'file={DISK},format=vhdx,if=ide',
        '-boot','order=d','-display','none',
        '-monitor','tcp:127.0.0.1:4444,server,nowait'])

def render(data):
    rows = []
    for r in range(25):
        line = []
        for c in range(80):
            i = (r * 80 + c) * 2
            ch = data[i] if i < len(data) else 0x20
            if ch < 0x20 or ch == 0x7f:
                ch = 0x20
            line.append(chr(ch))
        rows.append(''.join(line).rstrip())
    return '\n'.join(rows)

def one_app(app, keys_extra):
    s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
    s.settimeout(12.0)
    buf = b''
    def w(cmd, wait):
        s.sendall((cmd + '\n').encode())
        time.sleep(wait)
    try:
        w('cont', 0.4)
        time.sleep(1.0)
        for k in ['r','u','n','spc','slash','b','i','n','slash'] + list(app) + ['dot','c','e','ret']:
            w(f'sendkey {k}', 0.25)
        time.sleep(3)
        for k in keys_extra:
            w(f'sendkey {k}', 0.25)
            time.sleep(1.0)
        time.sleep(2)
        w('stop', 0.5)
        time.sleep(0.4)
        for off in range(0, 4000, 400):
            w(f'xp /200bx 0x{0xb8000+off:x}', 0.12)
        time.sleep(0.8)
        while True:
            try:
                d = s.recv(65536)
            except socket.timeout:
                break
            if not d:
                break
            buf += d
    except Exception as e:
        buf += f'ERR {e}'.encode()
    s.close()
    text = buf.decode('latin1', 'replace')
    data = bytearray()
    for line in text.splitlines():
        line = line.strip()
        if ':' not in line:
            continue
        rest = line.split(':', 1)[1]
        for tok in rest.split():
            tok = tok.strip()
            try:
                if tok.startswith('0x'):
                    data.append(int(tok[2:], 16))
                else:
                    data.append(int(tok, 16))
            except ValueError:
                pass
    return render(data)

apps = {
    'calc':    ['2','shift-equal','3','ret','q','u','i','t','ret'],
    'hello':   [],
    'sysinfo': [],
    'demo':    ['spc'],
}

results = {}
for app, extra in apps.items():
    kill_qemu()
    start_qemu()
    time.sleep(22)
    results[app] = one_app(app, extra)
    print(f'===== {app} =====')
    print(results[app])
    print()

print('ALL DONE')
