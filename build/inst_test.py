#!/usr/bin/env python3
"""inst_test.py - drive the graphical installer through the QEMU monitor.

    python build/inst_test.py <outdir> [extra qemu args...]

Boots catos.iso, types `install`, waits for the mode-13h panel, saves
screenshots, then walks the keyboard: Down (select the second disk),
Enter (install), waits for the progress bar to finish, Enter (done).
Prints the serial log tail so failures can be told from a blank screen.
"""
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r"F:\Tools\qemu\qemu-system-i386.exe"
KEY = {' ': 'spc', '-': 'minus', '.': 'dot', '/': 'slash', '\n': 'ret',
       ':': 'shift-semicolon', '_': 'shift-minus'}


def keyname(ch):
    if ch in KEY:
        return KEY[ch]
    if 'A' <= ch <= 'Z':
        return 'shift-' + ch.lower()
    return ch


class Mon:
    def __init__(self, port):
        for _ in range(80):
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=2)
                break
            except OSError:
                time.sleep(0.2)
        else:
            raise RuntimeError("monitor not reachable")
        self.s.settimeout(3)
        try:
            self.s.recv(4096)
        except OSError:
            pass

    def cmd(self, text):
        self.s.sendall((text + "\n").encode())
        time.sleep(0.15)
        try:
            return self.s.recv(65536).decode(errors="replace")
        except OSError:
            return ""

    def type(self, text):
        for ch in text:
            self.cmd("sendkey " + keyname(ch))

    def shot(self, path):
        for _ in range(3):
            self.cmd("screendump " + path)
            time.sleep(0.4)
            if os.path.exists(path) and os.path.getsize(path) > 1000:
                return True
        return False


def main():
    outdir = sys.argv[1]
    extra = sys.argv[2:]
    os.makedirs(outdir, exist_ok=True)
    log = os.path.join(outdir, "serial.log")
    if os.path.exists(log):
        os.remove(log)

    port = 4477
    args = [QEMU, "-m", "256", "-display", "none",
            "-cdrom", os.path.join(ROOT, "catos.iso"), "-boot", "order=d",
            "-serial", "file:" + log,
            "-monitor", "tcp:127.0.0.1:%d,server,nowait" % port] + extra
    proc = subprocess.Popen(args, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    try:
        mon = Mon(port)
        deadline = time.time() + 90
        while time.time() < deadline:
            try:
                if "[sh] prompt" in open(log, encoding="utf-8", errors="replace").read():
                    break
            except OSError:
                pass
            time.sleep(0.5)
        time.sleep(2)

        mon.type("install\n")
        time.sleep(2.5)
        mon.shot(os.path.join(outdir, "10_panel.png"))
        print("panel shot")

        mon.cmd("sendkey down")
        time.sleep(0.6)
        mon.shot(os.path.join(outdir, "11_select1.png"))

        mon.cmd("sendkey ret")
        time.sleep(1.0)
        mon.shot(os.path.join(outdir, "12_start.png"))
        # formatting + 26 app writes over USB takes a while
        for i in range(12):
            time.sleep(5)
            mon.shot(os.path.join(outdir, "13_progress_%02d.png" % i))
        mon.cmd("sendkey ret")
        time.sleep(1.0)
        mon.shot(os.path.join(outdir, "14_after.png"))
        mon.cmd("quit")
    finally:
        time.sleep(0.5)
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
    tail = open(log, encoding="utf-8", errors="replace").read()[-800:]
    print("--- serial tail ---")
    print(tail)
    return 0


if __name__ == "__main__":
    sys.exit(main())
