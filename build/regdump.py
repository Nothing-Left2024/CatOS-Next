import socket, time, re
for i in range(12):
    s = socket.create_connection(('127.0.0.1', 4444), timeout=5)
    f = s.makefile('rwb', buffering=0)
    f.write(b'info registers\n'); time.sleep(0.15)
    data = b''
    try:
        while True:
            chunk = s.recv(65536)
            if not chunk: break
            data += chunk
    except socket.timeout:
        pass
    txt = data.decode('latin1')
    m = re.search(r'EIP=([0-9a-f]+)', txt)
    eip = m.group(1) if m else '?'
    m2 = re.search(r'EAX=([0-9a-f]+)', txt); eax=m2.group(1) if m2 else '?'
    m3 = re.search(r'EDX=([0-9a-f]+)', txt); edx=m3.group(1) if m3 else '?'
    m4 = re.search(r'ECX=([0-9a-f]+)', txt); ecx=m4.group(1) if m4 else '?'
    print(f"sample {i}: EIP=0x{eip} EAX=0x{eax} ECX=0x{ecx} EDX=0x{edx}")
    s.close(); time.sleep(0.1)
