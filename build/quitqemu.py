import socket, time

s = socket.create_connection(('127.0.0.1', 4444), timeout=6)
s.settimeout(3.0)
try:
    s.sendall(b'quit\n')
    time.sleep(2.0)
except Exception as e:
    print('ERR', e)
s.close()
print('quit sent')
