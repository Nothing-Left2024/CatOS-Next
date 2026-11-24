# batch_compile.py - compile several guest source files in one session,
# report alive/dead and screen tail after each.
import socket, sys, time, subprocess

MON = ('127.0.0.1', 4444)

def mon(cmds, wait=0.15):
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

def send_cmd(cmdline):
    for ch in cmdline:
        if ch == ' ': mon(['sendkey spc'], 0.04)
        elif ch == '.': mon(['sendkey dot'], 0.04)
        elif ch == '/': mon(['sendkey slash'], 0.04)
        elif ch == '-': mon(['sendkey minus'], 0.04)
        elif ch == '=': mon(['sendkey equal'], 0.04)
        elif ch == ',': mon(['sendkey comma'], 0.04)
        elif ch == '(': mon(['sendkey shift-9'], 0.04)
        elif ch == ')': mon(['sendkey shift-0'], 0.04)
        elif ch == '!': mon(['sendkey shift-1'], 0.04)
        elif ch == '+': mon(['sendkey shift-equal'], 0.04)
        elif ch == '*': mon(['sendkey shift-8'], 0.04)
        elif ch == '%': mon(['sendkey shift-5'], 0.04)
        elif ch == '\n': mon(['sendkey ret'], 0.04)
        else: mon([f'sendkey {ch}'], 0.04)
    mon(['sendkey ret'], 0.1)

def alive():
    r = subprocess.run(['powershell','-NoProfile','-Command',
        "(Get-Process qemu-system-i386 -ErrorAction SilentlyContinue) -ne $null"],
        capture_output=True, text=True)
    return r.stdout.strip() == 'True'

# pairs: (src, out)
jobs = [("1.c","1.asm"),("2.c","2.asm"),("4.c","4.asm"),("5.c","5.asm")]
for src, out in jobs:
    if not alive():
        print(f"### {src}: QEMU already DEAD before compile"); break
    cmd = f"run /bin/gcc.ce gcc {src} {out}"
    send_cmd(cmd)
    time.sleep(2.0)
    a = alive()
    print(f"===== {src} -> {out}  alive={a}")
    if not a:
        print("*** QEMU DEAD after this compile ***"); break
    for line in parse(read_screen())[-3:]:
        print("   |", line)
    time.sleep(0.5)
