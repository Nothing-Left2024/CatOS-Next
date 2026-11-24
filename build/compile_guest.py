# compile_guest.py - send a compile command to the running guest, wait,
# report screen text and whether QEMU is still alive.
# usage: python compile_guest.py "<command line>"
import socket, sys, time, subprocess, os

MON = ('127.0.0.1', 4444)
ROOT = r"I:\Files\CatOS-grub"

def mon(cmds, wait=0.2):
    s = socket.create_connection(MON, timeout=5)
    f = s.makefile('rwb', buffering=0)
    out = []
    for c in cmds:
        f.write((c + '\n').encode()); time.sleep(wait)
    time.sleep(0.2)
    try:
        while True:
            s.settimeout(0.3); d = f.read(65536)
            if not d: break
            out.append(d.decode('latin1'))
    except Exception:
        pass
    s.close(); return ''.join(out)

def read_screen():
    chunks = []
    for off in range(0, 4000, 400):
        chunks.append(mon([f'xp /200bx 0x{0xb8000+off:x}'], 0.12))
    return ''.join(chunks)

def parse(text):
    data = bytearray()
    for line in text.splitlines():
        line = line.strip()
        if ':' not in line: continue
        _, rest = line.split(':', 1)
        for tok in rest.split():
            try: data.append(int(tok, 16))
            except ValueError: pass
    rows = []
    for r in range(25):
        line = []
        for c in range(80):
            i = (r*80+c)*2
            ch = data[i] if i < len(data) else 0x20
            if ch < 0x20 or ch == 0x7f: ch = 0x20
            line.append(chr(ch))
        rows.append(''.join(line).rstrip())
    return '\n'.join(rows)

KEYMAP = {'ret':'ret','spc':'spc','esc':'esc','tab':'tab','bs':'backspace'}
def send_cmd(cmdline):
    for ch in cmdline:
        if ch == ' ': mon(['sendkey spc'], 0.05)
        elif ch == '.': mon(['sendkey dot'], 0.05)
        elif ch == '/': mon(['sendkey slash'], 0.05)
        elif ch == '-': mon(['sendkey minus'], 0.05)
        elif ch == '=': mon(['sendkey equal'], 0.05)
        elif ch == ',': mon(['sendkey comma'], 0.05)
        elif ch == '(': mon(['sendkey shift-9'], 0.05)
        elif ch == ')': mon(['sendkey shift-0'], 0.05)
        elif ch == '!': mon(['sendkey shift-1'], 0.05)
        elif ch == '+': mon(['sendkey shift-equal'], 0.05)
        elif ch == '*': mon(['sendkey shift-8'], 0.05)
        elif ch == '%': mon(['sendkey shift-5'], 0.05)
        elif ch == '\n': mon(['sendkey ret'], 0.05)
        else: mon([f'sendkey {ch}'], 0.05)
    mon(['sendkey ret'], 0.1)

def alive():
    r = subprocess.run(['powershell','-NoProfile','-Command',
        "(Get-Process qemu-system-i386 -ErrorAction SilentlyContinue) -ne $null"],
        capture_output=True, text=True)
    return r.stdout.strip() == 'True'

cmd = sys.argv[1] if len(sys.argv) > 1 else "run /bin/gcc.ce gcc 1.c 1.asm"
send_cmd(cmd)
time.sleep(2.5)
print("ALIVE" if alive() else "*** QEMU DEAD (CPU stopped / exited) ***")
print("---- screen ----")
print(parse(read_screen()))
