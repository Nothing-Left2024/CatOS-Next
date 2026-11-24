# gcc_batch_slow.py - slow single-connection gcc batch regression on live guest.
# Compiles N.c -> N.asm one at a time, checks QEMU alive after each, stops on death.
# usage: python gcc_batch_slow.py 1 2 3 4 5 6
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
        mon('sendkey ' + KEYMAP.get(ch, ch), delay)
    mon('sendkey ret', 0.3)

def alive():
    r = subprocess.run(['powershell', '-NoProfile', '-Command',
        "(Get-Process qemu-system-i386 -ErrorAction SilentlyContinue) -ne $null"],
        capture_output=True, text=True)
    return r.stdout.strip() == 'True'

def tail_lines():
    mon('pmemsave 0xb8000 4000 vga_batch.bin', 0.3)
    data = open('vga_batch.bin', 'rb').read(4000)
    rows = []
    for r in range(25):
        row = ''
        for c in range(80):
            i = (r * 80 + c) * 2
            ch = data[i]
            row += chr(ch) if 32 <= ch < 127 else ' '
        rows.append(row.rstrip())
    return [x for x in rows if x.strip()][-4:]

nums = sys.argv[1:] or ['1', '2', '3', '4', '5', '6']
mon('sendkey esc', 0.2)
for n in nums:
    if not alive():
        print(f"### QEMU DEAD before {n}.c"); break
    send_line(f'gcc {n}.c {n}.asm')
    time.sleep(2.5)
    a = alive()
    print(f'===== {n}.c -> {n}.asm  alive={a}')
    if not a:
        print('*** QEMU DEAD after this compile ***')
        break
    for line in tail_lines():
        print('   |', line)
    time.sleep(0.4)
s.close()
