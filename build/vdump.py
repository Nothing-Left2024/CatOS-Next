#!/usr/bin/env python3
"""vdump.py - read CatOS VGA text buffer via QEMU monitor (stable chunked read)."""
import socket, sys, time

def mon(cmds, wait=0.12):
    s = socket.create_connection(('127.0.0.1', 4444), timeout=4)
    s.settimeout(2.0)
    buf = b''
    try:
        for c in cmds:
            s.sendall((c + '\n').encode())
            time.sleep(wait)
        time.sleep(0.15)
        while True:
            try:
                d = s.recv(65536)
            except socket.timeout:
                break
            if not d:
                break
            buf += d
    except Exception:
        pass
    s.close()
    return buf.decode('latin1', 'replace')

def read_screen():
    s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
    s.settimeout(6.0)
    buf = b''
    try:
        for off in range(0, 4000, 400):
            s.sendall(f'xp /200bx 0x{0xb8000+off:x}\n'.encode())
            time.sleep(0.15)
        time.sleep(0.3)
        while True:
            try:
                d = s.recv(65536)
            except socket.timeout:
                break
            if not d:
                break
            buf += d
    except Exception:
        pass
    s.close()
    text = buf.decode('latin1', 'replace')
    data = bytearray()
    for line in text.splitlines():
        line = line.strip()
        if ':' not in line:
            continue
        rest = line.split(':', 1)[1]
        for tok in rest.split():
            try:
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
    data = read_screen()
    txt = render(data)
    if len(sys.argv) > 1 and sys.argv[1] == 'raw':
        print(data.hex())
    else:
        print(txt)
