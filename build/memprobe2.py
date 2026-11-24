import socket, time

def mon(cmd, host='127.0.0.1', port=4444, timeout=4):
    s = socket.create_connection((host, port), timeout=timeout)
    s.settimeout(timeout)
    data = b''
    try:
        s.sendall(cmd.encode() + b'\n')
        time.sleep(0.8)
        while True:
            try:
                chunk = s.recv(65536)
            except socket.timeout:
                break
            if not chunk:
                break
            data += chunk
    finally:
        s.close()
    return data.decode('utf-8', 'replace')

IB = 0x1489268
print(mon('xp /24bx 0x%x' % IB))
print('---')
# also desc0
print(mon('xp /8bx 0x1487920'))
