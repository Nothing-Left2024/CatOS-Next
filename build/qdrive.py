# build/qdrive.py - QEMU monitor driver with stable 0.5s key spacing
#   qdrive.py type <text> [--ret] [--pause N]
#   qdrive.py shot <ppm>
import socket, sys, time

def conn():
    s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
    return s, s.makefile('rwb')

def mon(s, f, cmd, wait=0.6):
    f.write(cmd.encode() + b'\n'); f.flush()
    time.sleep(wait)
    s.settimeout(0.4)
    buf = b''
    try:
        while True:
            c = f.read(1024)
            if not c: break
            buf += c
            if b'(qemu) ' in buf: break
    except (socket.timeout, OSError):
        pass
    return buf.decode('utf-8', 'replace')

KEYMAP = {
    ' ': 'spc', '!': 'shift-1', '"': 'shift-apostrophe', '#': 'shift-3',
    '$': 'shift-4', '&': 'shift-7', "'": 'apostrophe', '(': 'shift-9',
    ')': 'shift-0', ':': 'shift-semicolon', ';': 'semicolon', '<': 'shift-comma',
    '>': 'shift-dot', '@': 'shift-2', '\\': 'backslash', '|': 'shift-backslash',
    '~': 'shift-grave_accent', '^': 'shift-6', '{': 'shift-bracket_left',
    '}': 'shift-bracket_right', '`': 'grave_accent', '\n': 'ret',
    '\t': 'tab', '\x0e': 'ctrl-o', '\x18': 'ctrl-x', '\x19': 'ctrl-y', '\x15': 'ctrl-u',
}

def key_for(ch):
    if ch in KEYMAP: return KEYMAP[ch]
    if ch == '/': return 'slash'
    if ch == '.': return 'dot'
    if ch == '-': return 'minus'
    if ch == '_': return 'shift-minus'
    if ch == '+': return 'shift-equal'
    if ch == '*': return 'shift-8'
    if ch == '%': return 'shift-5'
    if ch == '=': return 'equal'
    if ch == '?': return 'shift-slash'
    if ch == ',': return 'comma'
    if ch == '[': return 'bracket_left'
    if ch == ']': return 'bracket_right'
    if ch.isalpha() or ch.isdigit(): return ch
    return None

def type_line(s, f, text, pause=0.5, end_ret=True):
    text = text.replace('\\x0e', '\x0e').replace('\\x18', '\x18').replace('\\x19', '\x19').replace('\\x15', '\x15')
    for ch in text:
        k = key_for(ch)
        if k is None:
            print('unsupported char %r' % ch); continue
        mon(s, f, 'sendkey %s' % k, pause)
    if end_ret:
        mon(s, f, 'sendkey ret', 1.0)

def main():
    args = sys.argv[1:]
    if not args:
        print('usage: qdrive.py type <text> | shot <ppm>'); return
    s, f = conn()
    if args[0] == 'type':
        pause = 0.5
        rest = args[1:]
        er = True
        if '--noret' in rest:
            er = False
            rest = [x for x in rest if x != '--noret']
        for i, a in enumerate(rest):
            if a == '--pause' and i + 1 < len(rest):
                pause = float(rest[i + 1])
                rest = rest[:i] + rest[i + 2:]
                break
        type_line(s, f, ' '.join(rest), pause, end_ret=er)
        time.sleep(1.0)
    elif args[0] == 'shot':
        mon(s, f, 'screendump %s' % args[1], 0.8)

if __name__ == '__main__':
    main()
