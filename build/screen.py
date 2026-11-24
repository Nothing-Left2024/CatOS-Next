# screen.py - read CatOS VGA text buffer (0xB8000) via QEMU monitor, print as 80x25 text.
# Usage:
#   python screen.py dump            -> print current screen text
#   python screen.py key <keys...>   -> send keys (f,o,r,m,a,t,ret,...) then dump
#   python screen.py cmd <cmdline>   -> send whole command as chars then ret, then dump
import socket, sys, time

MON = ('127.0.0.1', 4444)

def mon(cmds, wait=0.25):
    s = socket.create_connection(MON, timeout=5)
    f = s.makefile('rwb', buffering=0)
    out = []
    for c in cmds:
        f.write((c + '\n').encode())
        time.sleep(wait)
    # drain
    time.sleep(0.2)
    try:
        while True:
            s.settimeout(0.3)
            d = f.read(65536)
            if not d:
                break
            out.append(d.decode('latin1'))
    except Exception:
        pass
    s.close()
    return ''.join(out)

def read_screen():
    # 0xB8000 is 80x25x2 = 4000 bytes; read in chunks of 400 bytes
    chunks = []
    for off in range(0, 4000, 400):
        chunks.append(mon([f'xp /200bx 0x{0xb8000+off:x}'], 0.15))
    return ''.join(chunks)

def parse_hexdump(text):
    # parse monitor hexdump lines: "000b8000: xx xx xx ..."
    data = bytearray()
    for line in text.splitlines():
        line = line.strip()
        if not line or ':' not in line:
            continue
        addr, rest = line.split(':', 1)
        try:
            base = int(addr.strip(), 16)
        except ValueError:
            continue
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

KEYMAP = {
    'ret': 'ret', 'enter': 'ret', 'spc': 'spc', 'esc': 'esc',
    'tab': 'tab', 'bs': 'backspace', 'del': 'delete',
}
def send_key(k):
    mon([f'sendkey {k}'], 0.08)

def send_cmd(cmdline):
    for ch in cmdline:
        if ch == ' ':
            send_key('spc')
        elif ch == '\n':
            send_key('ret')
        elif ch == '.':
            send_key('dot')
        elif ch == '/':
            send_key('slash')
        elif ch == '-':
            send_key('minus')
        elif ch == '=':
            send_key('equal')
        elif ch == ',':
            send_key('comma')
        elif ch == ':':
            send_key('shift-semicolon')
        elif ch == '_':
            send_key('shift-minus')
        elif ch == '(':
            send_key('shift-9')
        elif ch == ')':
            send_key('shift-0')
        elif ch == '!':
            send_key('shift-1')
        elif ch == '?':
            send_key('shift-slash')
        elif ch == '+':
            send_key('shift-equal')
        elif ch == '*':
            send_key('shift-8')
        elif ch == '%':
            send_key('shift-5')
        else:
            send_key(ch)
    send_key('ret')
    time.sleep(0.5)

if __name__ == '__main__':
    args = sys.argv[1:]
    if not args:
        print(render(parse_hexdump(read_screen())))
    elif args[0] == 'dump':
        print(render(parse_hexdump(read_screen())))
    elif args[0] == 'cmd':
        send_cmd(' '.join(args[1:]))
        print(render(parse_hexdump(read_screen())))
    elif args[0] == 'key':
        for k in args[1:]:
            send_key(KEYMAP.get(k, k))
        time.sleep(0.5)
        print(render(parse_hexdump(read_screen())))
