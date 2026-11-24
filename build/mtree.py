import socket, time

def mon(cmd, host='127.0.0.1', port=4444, timeout=4):
    s = socket.create_connection((host, port), timeout=timeout)
    s.settimeout(timeout)
    data = b''
    try:
        s.sendall(cmd.encode() + b'\n')
        time.sleep(1.2)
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
# print last 3000 chars (after (qemu) prompt noise)
lines = out.splitlines()
# find lines containing 500000 or ram or pcnet
for ln in lines:
    if '500000' in ln or '0000000000000000' in ln and 'ram' in ln:
        print(ln)
print('--- tail ---')
print('\n'.join(lines[-40:]))
