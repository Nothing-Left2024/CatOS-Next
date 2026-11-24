#!/usr/bin/env python3
"""verify_keys.py - reboot QEMU, type a probe line with dot/slash/underscore/
colon keys, dump VGA to see which key names actually work."""
import socket, time, subprocess, os, signal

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

# kill and restart QEMU
s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
s.settimeout(10.0)
def w(cmd, wait=0.4):
    s.sendall((cmd + '\n').encode())
    time.sleep(wait)
try:
    w('cont', 0.4)
    time.sleep(1.0)
    # probe:  1 . 2 / 3 _ 4 : 5   -> expect "1.2/3_4:5"
    for k in ['1','dot','2','slash','3','shift-minus','4','shift-semicolon','5']:
        w(f'sendkey {k}', 0.45)
    w('sendkey ret', 0.4)
    time.sleep(1.5)
    w('stop', 0.5)
    w('pmemsave 0xb8000 4000 K:/Files/CatOS-grub/build/vga.dump', 0.4)
    time.sleep(0.4)
    d = open(r'K:\Files\CatOS-grub\build\vga.dump','rb').read()
    s.close()
    print(render(d))
except Exception as e:
    print('ERR', e)
    s.close()
