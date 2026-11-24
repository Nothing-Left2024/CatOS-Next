import socket, time, sys

def mon(cmd, host='127.0.0.1', port=4444, timeout=5):
    s = socket.create_connection((host, port), timeout=timeout)
    s.settimeout(timeout)
    data = b''
    try:
        s.sendall(cmd.encode() + b'\n')
        time.sleep(0.6)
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

# guest physical addresses from netdiag
IB   = 0x1489268   # init block
TXD0 = 0x1487920   # tx descriptor 0 (tdra)
TXD1 = 0x1487928
BUF0 = 0x1487980   # tx buffer 0

print('=== init block @ 0x%x ===' % IB)
print(mon('xp /24bx 0x%x' % IB))
print('=== tx desc0 @ 0x%x ===' % TXD0)
print(mon('xp /8bx 0x%x' % TXD0))
print('=== tx desc1 @ 0x%x ===' % TXD1)
print(mon('xp /8bx 0x%x' % TXD1))
print('=== tx buf0 first 64 bytes ===')
print(mon('xp /64bx 0x%x' % BUF0))
