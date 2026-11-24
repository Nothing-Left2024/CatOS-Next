# guest_batch.py - compile injected cases on the live guest, one per command,
# check QEMU alive after each; stop and dump screen the moment it dies.
# usage: python guest_batch.py 1 2 3 4 5 6
import socket, sys, time, subprocess, os

MON = ('127.0.0.1', 4444)
ROOT = r"I:\Files\CatOS-grub"

def mon(cmds, wait=0.12):
    s = socket.create_connection(MON, timeout=5)
    f = s.makefile('rwb', buffering=0)
    out = []
    for c in cmds:
        f.write((c + '\n').encode()); time.sleep(wait)
    time.sleep(0.15)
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
        chunks.append(mon([f'xp /200bx 0x{0xb8000+off:x}'], 0.1))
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
    return [x for x in rows if x.strip()]

KEYMAP = {' ': 'spc', '.': 'dot', '/': 'slash', '-': 'minus', '=': 'equal',
          ',': 'comma', ':': 'shift-semicolon', '_': 'shift-minus', '(': 'shift-9',
          ')': 'shift-0', '!': 'shift-1', '?': 'shift-slash', '+': 'shift-equal',
          '*': 'shift-8', '%': 'shift-5'}

def send_cmd(cmdline):
    for ch in cmdline:
        if ch in KEYMAP:
            mon([f'sendkey {KEYMAP[ch]}'], 0.035)
        else:
            mon([f'sendkey {ch}'], 0.035)
    mon(['sendkey ret'], 0.1)

def alive():
    r = subprocess.run(['powershell','-NoProfile','-Command',
        "(Get-Process qemu-system-i386 -ErrorAction SilentlyContinue) -ne $null"],
        capture_output=True, text=True)
    return r.stdout.strip() == 'True'

nums = sys.argv[1:] or ['1','2','3','4','5','6']
for n in nums:
    if not alive():
        print(f"### QEMU already DEAD before {n}.c"); break
    cmd = f"run /bin/gcc.ce gcc {n}.c {n}.s"
    send_cmd(cmd)
    time.sleep(2.2)
    a = alive()
    print(f"===== {n}.c -> {n}.s  alive={a}")
    if not a:
        print("*** QEMU DEAD after this compile ***")
        break
    for line in parse(read_screen())[-4:]:
        print("   |", line)
    time.sleep(0.4)
