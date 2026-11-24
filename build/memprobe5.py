import socket, time

def mon(cmd, host='127.0.0.1', port=4444, timeout=5):
    s = socket.create_connection((host, port), timeout=timeout)
    s.settimeout(timeout)
    data = b''
    try:
        s.sendall(cmd.encode() + b'\n')
        time.sleep(1.5)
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

# read 0x500000 init block
out = mon('xp /6wx 0x500000')
print(out.split('(qemu)')[0])
