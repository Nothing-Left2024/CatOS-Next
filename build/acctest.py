#!/usr/bin/env python3
"""acctest.py - single-connection acceptance test for one CE app.
Usage:
  python acctest.py hello
  python acctest.py calc        (2+3 then quit)
  python acctest.py demo        (space to pass getch)
  python acctest.py sysinfo
  python acctest.py calc --out  (also write K:\\Files\\CatOS-grub\\build\\out.txt)
Prints the VGA screen after the run.
"""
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

app = sys.argv[1] if len(sys.argv) > 1 else 'hello'
out = len(sys.argv) > 2 and sys.argv[2] == '--out'
s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
s.settimeout(12.0)
buf = b''
def w(cmd, wait):
    s.sendall((cmd + '\n').encode())
    time.sleep(wait)

try:
    w('cont', 0.4)
    time.sleep(1.0)
    # run /bin/<app>.ce
    for k in ['r','u','n','spc','slash','b','i','n','slash'] + list(app) + ['dot','c','e','ret']:
        w(f'sendkey {k}', 0.4)
    time.sleep(3)
    if app == 'calc':
        for k in ['2','shift-equal','3','ret']:
            w(f'sendkey {k}', 0.4)
        time.sleep(2)
        for k in ['q','u','i','t','ret']:
            w(f'sendkey {k}', 0.4)
        time.sleep(2)
    elif app == 'demo':
        w('sendkey spc', 0.4)
        time.sleep(2)
    # stop then dump VGA via pmemsave (reliable; xp over monitor drops data)
    w('stop', 0.5)
    time.sleep(0.3)
    w('pmemsave 0xb8000 4000 K:/Files/CatOS-grub/build/vga.dump', 0.5)
    time.sleep(0.5)
    try:
        d = open(r'K:\Files\CatOS-grub\build\vga.dump', 'rb').read()
    except OSError:
        d = b''
    s.close()
    result = render(d)
    if out:
        with open(r'K:\Files\CatOS-grub\build\out.txt', 'w', encoding='utf-8') as f:
            f.write(result)
    print(result)
    sys.exit(0)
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
result = render(data)
if out:
    with open(r'K:\Files\CatOS-grub\build\out.txt', 'w', encoding='utf-8') as f:
        f.write(result)
print(result)
