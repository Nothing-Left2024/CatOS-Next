"""Boot an installed CatOS disk headless and run shell commands, then dump
the text screen.

Usage:
  python build/t_boot_check.py <disk.img> [--ide] [--cmd "ls /"] [--cmd ...]

Commands are typed through the QEMU monitor (sendkey), the screen is read
back from 0xb8000, so this works even though the setup panel uses graphics.
"""
import os
import socket
import subprocess
import sys
import time

QEMU = r"F:\Tools\qemu\qemu-system-i386.exe"
PORT = 4701
KEY = {' ': 'spc', '/': 'slash', '.': 'dot', '-': 'minus', '_': 'shift-minus'}


def main():
    disk = sys.argv[1]
    use_ide = '--ide' in sys.argv
    cmds = [sys.argv[i + 1] for i, a in enumerate(sys.argv) if a == '--cmd']
    if use_ide:
        drive = ["-drive", "file=%s,format=raw,if=ide,index=0,media=disk" % disk]
    else:
        drive = ["-drive", "file=%s,format=raw,if=none,id=d0" % disk,
                 "-device", "ich9-ahci,id=ahci0",
                 "-device", "ide-hd,drive=d0,bus=ahci0.0"]
    log = 'build/boot_check.log'
    if os.path.exists(log):
        os.remove(log)
    p = subprocess.Popen([QEMU, "-m", "256", "-display", "none", "-nic", "none"] +
                         drive + ["-boot", "order=c", "-serial", "file:" + log,
                         "-monitor", "tcp:127.0.0.1:%d,server,nowait" % PORT],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ser():
        try:
            return open(log, errors='replace').read()
        except OSError:
            return ""

    def screen():
        s.sendall(b'pmemsave 0xb8000 4000 build/boot_check_vga.bin\n')
        time.sleep(0.7)
        raw = open('build/boot_check_vga.bin', 'rb').read()
        rows = []
        for row in range(25):
            c = raw[row * 160:(row + 1) * 160]
            t = "".join(chr(c[i]) if 32 <= c[i] < 127 else ' '
                        for i in range(0, 160, 2)).rstrip()
            if t:
                rows.append(t)
        return "\n".join(rows)

    try:
        for _ in range(80):
            try:
                s = socket.create_connection(("127.0.0.1", PORT), timeout=2)
                break
            except OSError:
                time.sleep(0.25)
        s.settimeout(1)
        time.sleep(0.4)
        try:
            while s.recv(65536):
                pass
        except OSError:
            pass

        t0 = time.time()
        while time.time() - t0 < 70 and "[sh] prompt" not in ser():
            time.sleep(0.5)
        print("prompt after %.0fs" % (time.time() - t0))
        time.sleep(1.0)

        for cmd in cmds:
            for ch in cmd:
                s.sendall(("sendkey %s\n" % KEY.get(ch, ch)).encode())
                time.sleep(0.08)
            s.sendall(b"sendkey ret\n")
            time.sleep(2.2)
            print("=== `%s` ===" % cmd)
            print(screen())
            print()
        s.sendall(b"quit\n")
    finally:
        time.sleep(0.3)
        try:
            p.terminate()
            p.wait(timeout=5)
        except Exception:
            p.kill()


if __name__ == '__main__':
    main()
