import socket, time

def mon(cmd, host='127.0.0.1', port=4444, timeout=4):
    s = socket.create_connection((host, port), timeout=timeout)
    s.settimeout(timeout)
    data = b''
    try:
        s.sendall(cmd.encode() + b'\n')
        time.sleep(1.0)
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

# single command, parse last line
out = mon('xp /6wx 0x14892A8')
print(repr(out))
print('---')
