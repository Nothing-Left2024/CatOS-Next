#!/usr/bin/env python3
"""curltest.py - run `curl http://10.0.2.2:8080/<file>` in the CatOS shell
and dump the VGA screen via pmemsave (reliable)."""
import socket, sys, time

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

# keys for: curl http://10.0.2.2:8080/build_log.txt   (all lowercase, slow)
KEYS = ['c','u','r','l','spc','h','t','t','p','shift-semicolon','slash','slash',
        '1','0','dot','0','dot','2','dot','2','shift-semicolon',
        '8','0','8','0','slash','b','u','i','l','d','shift-minus','l','o','g','dot',
        't','x','t','ret']

s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
s.settimeout(10.0)
def w(cmd, wait):
    s.sendall((cmd + '\n').encode())
    time.sleep(wait)
try:
    w('cont', 0.4)
    time.sleep(1.0)
    for k in KEYS:
        w(f'sendkey {k}', 0.4)
    time.sleep(12)               # let ARP + TCP + HTTP complete
    w('stop', 0.5)
    time.sleep(0.3)
    w('pmemsave 0xb8000 4000 K:/Files/CatOS-grub/build/vga.dump', 0.4)
    time.sleep(0.4)
    d = open(r'K:\Files\CatOS-grub\build\vga.dump', 'rb').read()
    s.close()
    print(render(d))
except Exception as e:
    print('ERR', e)
    s.close()
