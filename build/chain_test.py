# chain_test.py - run the full shortcut toolchain on the live guest and verify
# QEMU stays alive after each step: nasm -> ld -> run, then gcc regression.
import socket, time, subprocess

MON = ('127.0.0.1', 4444)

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

steps = [
    ("nasm demo.s demo.o", 2.0),
    ("ld demo.o demo.ce", 2.0),
    ("run demo.ce", 1.5),
    ("gcc demo.c demo.asm", 2.0),
]
for cmd, wait in steps:
    if not alive():
        print("### QEMU DEAD before:", cmd); break
    send_cmd(cmd)
    time.sleep(wait)
    a = alive()
    print(f"===== `{cmd}` alive={a}")
    if not a:
        print("*** QEMU DEAD after this step ***"); break
    for line in parse(read_screen())[-4:]:
        print("   |", line)
    time.sleep(0.4)
