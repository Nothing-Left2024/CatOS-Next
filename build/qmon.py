# build/qmon.py - drive the QEMU monitor (telnet 4444) for CatOS tests.
#   qmon.py type <text>   -- type a command line via sendkey
#   qmon.py shot <ppm>    -- screendump to a .ppm file
import socket, sys, time

def conn():
    s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
    return s, s.makefile('rwb')

def mon(s, f, cmd, wait=0.8):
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

def sendkey(s, f, key):
    mon(s, f, 'sendkey %s' % key, 0.05)

KEYMAP = {
    ' ': 'spc', '!': 'shift-1', '"': 'shift-apostrophe', '#': 'shift-3',
    '$': 'shift-4', '&': 'shift-7', "'": 'apostrophe', '(': 'shift-9',
    ')': 'shift-0', ':': 'shift-semicolon', ';': 'semicolon', '<': 'shift-comma',
    '>': 'shift-dot', '@': 'shift-2', '\\': 'backslash', '|': 'shift-backslash',
    '~': 'shift-grave_accent', '^': 'shift-6', '{': 'shift-bracket_left',
    '}': 'shift-bracket_right', '`': 'grave_accent',
}

def type_line(s, f, text):
    for ch in text:
        if ch in KEYMAP:
            sendkey(s, f, KEYMAP[ch])
        elif ch == '/':
            sendkey(s, f, 'slash')
        elif ch == '.':
            sendkey(s, f, 'dot')
        elif ch == '-':
            sendkey(s, f, 'minus')
        elif ch == '_':
            sendkey(s, f, 'shift-minus')
        elif ch == '+':
            sendkey(s, f, 'shift-equal')
        elif ch == '*':
            sendkey(s, f, 'shift-8')
        elif ch == '%':
            sendkey(s, f, 'shift-5')
        elif ch == '=':
            sendkey(s, f, 'equal')
        elif ch == '?':
            sendkey(s, f, 'shift-slash')
        elif ch == ',':
            sendkey(s, f, 'comma')
        elif ch == '[':
            sendkey(s, f, 'bracket_left')
        elif ch == ']':
            sendkey(s, f, 'bracket_right')
        elif ch.isalpha() or ch.isdigit():
            sendkey(s, f, ch)
        else:
            print('unsupported char %r' % ch)
        time.sleep(0.15)
    mon(s, f, 'sendkey ret', 1.2)

def main():
    args = sys.argv[1:]
    if not args:
        print('usage: qmon.py type <text> | shot <ppm>'); return
    s, f = conn()
    if args[0] == 'type':
        type_line(s, f, ' '.join(args[1:]))
        time.sleep(1.2)
    elif args[0] == 'shot':
        mon(s, f, 'screendump %s' % args[1], 1.2)
    s.close()

if __name__ == '__main__':
    main()
