#!/usr/bin/env python3
"""autotest.py - drive CatOS calc test via QEMU monitor with long timeouts.
Usage: python autotest.py [run|2+3|quit|dump]
"""
import socket, sys, time

def mon(cmds, wait=0.5, read_wait=3.0):
    s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
    s.settimeout(10.0)
    buf = b''
    try:
        for c in cmds:
            s.sendall((c + '\n').encode())
            time.sleep(wait)
        time.sleep(read_wait)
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
    return buf.decode('latin1', 'replace')

def read_screen():
    data = bytearray()
    for off in range(0, 4000, 400):
        t = mon([f'xp /200bx 0x{0xb8000+off:x}'], wait=0.3, read_wait=2.0)
        for line in t.splitlines():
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
    return bytes(data)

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

if __name__ == '__main__':
    if len(sys.argv) > 1 and sys.argv[1] == 'dump':
        print(render(read_screen()))
    elif len(sys.argv) > 1 and sys.argv[1] == 'run':
        for k in ['r','u','n','spc','slash','b','i','n','slash','c','a','l','c','dot','c','e','ret']:
            mon([f'sendkey {k}'], wait=0.25, read_wait=0.3)
        time.sleep(3)
        print(render(read_screen()))
    elif len(sys.argv) > 1 and sys.argv[1] == '2+3':
        for k in ['2','shift-equal','3','ret']:
            mon([f'sendkey {k}'], wait=0.25, read_wait=0.3)
        time.sleep(3)
        print(render(read_screen()))
    elif len(sys.argv) > 1 and sys.argv[1] == 'quit':
        for k in ['q','u','i','t','ret']:
            mon([f'sendkey {k}'], wait=0.25, read_wait=0.3)
        time.sleep(2)
        print(render(read_screen()))
    elif len(sys.argv) > 1 and sys.argv[1] == 'cont':
        mon(['cont'], wait=0.3, read_wait=1.0)
        print('cont sent')
    elif len(sys.argv) > 1 and sys.argv[1] == 'stop':
        mon(['stop'], wait=0.3, read_wait=1.0)
        print('stop sent')
    else:
        print(render(read_screen()))
