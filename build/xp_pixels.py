import socket, time
s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
f = s.makefile('rwb', buffering=0)
pts = [
    ('strip(12,42)  color0', '0xA348C'),
    ('line1(20,70)  yellow14', '0xA5794'),
    ('redrect(170,70) LRED12', '0xA582A'),
    ('green(257,70)  LGREEN10', '0xA5881'),
    ('circle(55,120) MAGE13', '0xA724F'),
    ('bg(100,100)    darkgrey8', '0xA7D64'),
]
for label, addr in pts:
    f.write(('xp /8bx ' + addr + '\n').encode())
time.sleep(1.2)
s.settimeout(0.5)
out = b''
try:
    while True:
        out += f.read(4096)
except Exception:
    pass
print(out.decode(errors='replace'))
s.close()
