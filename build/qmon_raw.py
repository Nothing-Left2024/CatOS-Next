import socket, sys, time, select

s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
buf = b''
def pump(seconds):
    global buf
    end = time.time() + seconds
    while time.time() < end:
        r, _, _ = select.select([s], [], [], 0.1)
        if r:
            c = s.recv(65536)
            if not c:
                break
            buf += c
            end = time.time() + 0.2

pump(0.5)                       # banner + first prompt
buf = b''
s.sendall((' '.join(sys.argv[1:]) + '\n').encode())
pump(2.5)
text = buf.decode('utf-8', 'replace')
# drop the echoed command prefix up to the last newline before the answer
print(text)
s.close()
