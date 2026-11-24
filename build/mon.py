import socket, sys, time

def mon(cmds):
    s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
    f = s.makefile('rwb')
    out = []
    for c in cmds:
        f.write(c.encode() + b'\n'); f.flush()
        time.sleep(0.35)
        buf = b''
        s.settimeout(0.5)
        try:
            while True:
                chunk = f.read(1024)
                if not chunk: break
                buf += chunk
                if b'(qemu) ' in buf: break
        except socket.timeout:
            pass
        out.append((c, buf.decode('utf-8', 'replace')))
    s.close()
    return out

def type_line(sock, text):
    """type one command line slowly (QEMU sendkey drops keys when fast)."""
    for ch in text:
        if ch == ' ':
            mon2(sock, "sendkey spc")
        elif ch == ':':
            mon2(sock, "sendkey shift-semicolon")
        elif ch == '/':
            mon2(sock, "sendkey slash")
        elif ch == '.':
            mon2(sock, "sendkey dot")
        elif ch == '-':
            mon2(sock, "sendkey minus")
        elif ch == '_':
            mon2(sock, "sendkey shift-minus")
        elif ch == '+':
            mon2(sock, "sendkey shift-equal")
        elif ch == '*':
            mon2(sock, "sendkey shift-8")
        elif ch == '%':
            mon2(sock, "sendkey shift-5")
        elif ch == '=':
            mon2(sock, "sendkey equal")
        elif ch == '?':
            mon2(sock, "sendkey shift-slash")
        elif ch == ',':
            mon2(sock, "sendkey comma")
        elif ch == '[':
            mon2(sock, "sendkey bracket_left")
        elif ch == ']':
            mon2(sock, "sendkey bracket_right")
        elif ch.isalpha() or ch.isdigit():
            mon2(sock, "sendkey %s" % ch)
        else:
            print("unsupported char %r" % ch)
        time.sleep(0.7)
    mon2(sock, "sendkey ret")

def mon2(sock, c, wait=0.06):
    sock.sendall(c.encode() + b"\n")
    time.sleep(wait)
    try:
        sock.settimeout(0.15)
        while sock.recv(65536):
            pass
    except Exception:
        pass

def render(path):
    with open(path, "rb") as f:
        data = f.read(4000)
    out = []
    for row in range(25):
        line = ""
        for col in range(80):
            i = (row * 80 + col) * 2
            c = data[i]
            line += chr(c) if 32 <= c < 127 else " "
        out.append(line.rstrip())
    return "\n".join(out)

if __name__ == '__main__':
    args = sys.argv[1:]
    if not args:
        print("usage: mon.py cmd ... | type <text> | shot <file> | render <file>")
    elif args[0] == 'type':
        text = ' '.join(args[1:])
        s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
        time.sleep(0.3)
        try:
            s.settimeout(0.5)
            while s.recv(65536):
                pass
        except Exception:
            pass
        type_line(s, text)
        time.sleep(1.0)
        s.close()
    elif args[0] == 'shot':
        mon(["pmemsave 0xb8000 4000 %s" % args[1].replace('\\', '/')])
    elif args[0] == 'render':
        print(render(args[1]))
    else:
        for c, o in mon(args):
            print('>>> ' + c)
            print(o)
