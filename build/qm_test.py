import socket, time, sys

HOST, PORT = "127.0.0.1", 4444

def connect():
    s = socket.create_connection((HOST, PORT), timeout=10)
    time.sleep(0.3)
    try:
        s.recv(4096)
    except socket.timeout:
        pass
    return s

def cmd(s, text):
    s.sendall((text + "\n").encode())
    time.sleep(0.4)
    try:
        return s.recv(4096).decode("utf-8", "ignore")
    except socket.timeout:
        return ""

def main():
    time.sleep(float(sys.argv[1]) if len(sys.argv) > 1 else 10)
    s = connect()
    cmd(s, "screendump I:/Files/CatOS-grub/build/q0.ppm")
    for ch in "desktop":
        cmd(s, "sendkey " + ch)
        time.sleep(0.35)
    cmd(s, "sendkey ret")
    time.sleep(2.0)
    cmd(s, "screendump I:/Files/CatOS-grub/build/q_gfx.ppm")
    time.sleep(1.0)
    cmd(s, "sendkey esc")
    time.sleep(2.0)
    cmd(s, "screendump I:/Files/CatOS-grub/build/q_text.ppm")
    s.close()
    print("done")

main()
