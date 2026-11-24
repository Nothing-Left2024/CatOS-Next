#!/usr/bin/env python3
"""fulltest.py - single-connection calc test: run calc -> 2+3 -> quit -> dump."""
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

s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
s.settimeout(12.0)
buf = b''
def w(cmd, wait):
    s.sendall((cmd + '\n').encode())
    time.sleep(wait)

try:
    w('cont', 0.5)
    time.sleep(1.5)
    # run /bin/calc.ce
    for k in ['r','u','n','spc','slash','b','i','n','slash','c','a','l','c','dot','c','e','ret']:
        w(f'sendkey {k}', 0.12)
    time.sleep(4)
    # 2+3
    for k in ['2','shift-equal','3','ret']:
        w(f'sendkey {k}', 0.12)
    time.sleep(4)
    # quit
    for k in ['q','u','i','t','ret']:
        w(f'sendkey {k}', 0.12)
    time.sleep(3)
    # stop then read VGA
    w('stop', 0.5)
    time.sleep(0.5)
    for off in range(0, 4000, 400):
        w(f'xp /200bx 0x{0xb8000+off:x}', 0.15)
    time.sleep(1.0)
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
print(render(data))
