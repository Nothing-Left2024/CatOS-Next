import socket, time

def mon(cmd, host='127.0.0.1', port=4444, timeout=6):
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

out = mon('info mtree -f')
# Print full output around pcnet and containers
lines = out.splitlines()
start = -1
for i, ln in enumerate(lines):
    if 'bus master container' in ln:
        start = i
        break
if start >= 0:
    print('\n'.join(lines[max(0,start-4):start+40]))
