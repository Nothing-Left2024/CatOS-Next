import socket, time
s = socket.create_connection(("127.0.0.1", 4444), timeout=5)
f = s.makefile("rwb", buffering=0)
out = []
def mon(c, w=0.3):
    f.write((c + "\n").encode()); time.sleep(w)
    s.settimeout(0.5); buf = b""
    try:
        while True:
            ch = f.read(4096)
            if not ch: break
            buf += ch
            if b"(qemu) " in buf: break
    except socket.timeout: pass
    out.append(c)
    out.append(buf.decode("utf-8", "replace"))

mon("info registers", 0.4)
mon("xp /32bx 0xA0000", 0.3)
mon("xp /32bx 0xB8000", 0.3)
s.close()
clean = "".join(ch if ch in "\n\r\t" or 32 <= ord(ch) < 127 else " " for ch in "\n".join(out))
open(r"I:\Files\CatOS-grub\build\diag_gfx.txt", "w", encoding="utf-8").write(clean)
print("done")
