# runapp.py - single-connection slow-key sendline, run a CE app, snapshot+render.
# usage: python runapp.py "/bin/bigwrite.ce" [extra args...]
import socket, sys, time, subprocess

MON = ('127.0.0.1', 4444)
s = socket.create_connection(MON, timeout=5)
f = s.makefile('rwb', buffering=0)

def mon(cmd, wait=0.15):
    f.write((cmd + '\n').encode())
    time.sleep(wait)

KEYMAP = {' ': 'spc', '.': 'dot', '/': 'slash', '-': 'minus', '=': 'equal',
          ',': 'comma', ':': 'shift-semicolon', '_': 'shift-minus',
          '(': 'shift-9', ')': 'shift-0', '?': 'shift-slash', '+': 'shift-equal',
          '*': 'shift-8', '%': 'shift-5'}

def send_line(line, delay=0.12):
    for ch in line:
        k = KEYMAP.get(ch, ch)
        mon('sendkey ' + k, delay)
    mon('sendkey ret', 0.3)

def read_buf(path):
    mon('pmemsave 0xb8000 4000 ' + path.replace('\\', '/'), 0.3)
    data = open(path, 'rb').read(4000)
    out = []
    for r in range(25):
        row = ''
        for c in range(80):
            i = (r * 80 + c) * 2
            ch = data[i]
            row += chr(ch) if 32 <= ch < 127 else ' '
        out.append(row.rstrip())
    print('\n'.join(x for x in out if x.strip()))

args = sys.argv[1:]
cmd = 'run ' + ' '.join(args)
# esc out of any half-typed line first, then send slowly
mon('sendkey esc', 0.2)
send_line(cmd)
time.sleep(1.2)
read_buf('vga_app.bin')
s.close()
