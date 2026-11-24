#!/usr/bin/env python3
"""qtest.py - drive a headless CatOS QEMU run through the monitor.

    python build/qtest.py <outdir> [extra qemu args...]

Boots catos.iso, types a fixed command script into the guest with
`sendkey`, and saves the VGA text plane (0xB8000) after every step.  Text
memory is read with `pmemsave` because `screendump` returns a blank frame
when QEMU runs with -display none.

Callers pass the storage configuration through the extra arguments, e.g.
    -device ahci,id=ahci -drive file=build/sata.img,format=raw,if=none,id=d0
    -device ide-hd,drive=d0,bus=ahci.0
"""
import os
import socket
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QEMU = r"F:\Tools\qemu\qemu-system-i386.exe"

KEY = {
    ' ': 'spc', '-': 'minus', '.': 'dot', '/': 'slash', '\n': 'ret',
    ':': 'shift-semicolon', '_': 'shift-minus',
}


def keyname(ch):
    if ch in KEY:
        return KEY[ch]
    if 'A' <= ch <= 'Z':
        return 'shift-' + ch.lower()
    return ch


class Mon:
    def __init__(self, port):
        for _ in range(60):
            try:
                self.s = socket.create_connection(("127.0.0.1", port), timeout=2)
                break
            except OSError:
                time.sleep(0.2)
        else:
            raise RuntimeError("monitor not reachable")
        self.s.settimeout(2)
        try:
            self.s.recv(4096)
        except OSError:
            pass

    def cmd(self, text):
        self.s.sendall((text + "\n").encode())
        time.sleep(0.12)
        try:
            return self.s.recv(65536).decode(errors="replace")
        except OSError:
            return ""

    def type(self, text):
        for ch in text:
            self.cmd("sendkey " + keyname(ch))


def screen(mon, outdir, name):
    base = os.path.join(outdir, name)
    raw = None
    for _ in range(10):
        mon.cmd("pmemsave 0xb8000 4000 " + base + ".bin")
        time.sleep(0.25)
        try:
            raw = open(base + ".bin", "rb").read()
        except OSError:
            continue
        if len(raw) == 4000:
            break
    if not raw or len(raw) != 4000:
        return
    lines = []
    for row in range(25):
        cells = raw[row * 160:(row + 1) * 160]
        lines.append("".join(chr(cells[i]) if 32 <= cells[i] < 127 else " "
                             for i in range(0, 160, 2)).rstrip())
    mon.cmd("screendump " + base + ".ppm")
    txt = "\n".join(lines).rstrip()
    open(base + ".txt", "w", encoding="utf-8").write(txt + "\n")
    print("---- " + name + " ----")
    print(txt)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    outdir = sys.argv[1]
    args_in = sys.argv[2:]
    script = live
    if args_in and args_in[0] in SCRIPTS:
        script = SCRIPTS[args_in[0]]
        args_in = args_in[1:]
    extra = args_in
    os.makedirs(outdir, exist_ok=True)

    port = 4455
    log = os.path.join(outdir, "serial.log")
    if os.path.exists(log):
        os.remove(log)

    args = [QEMU, "-m", "256", "-display", "none",
            "-cdrom", os.path.join(ROOT, "catos.iso"),
            "-boot", "order=d",
            "-serial", "file:" + log,
            "-monitor", "tcp:127.0.0.1:%d,server,nowait" % port] + extra
    proc = subprocess.Popen(args, stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL)
    try:
        mon = Mon(port)
        # Wait for the shell to report readiness on the serial log instead of
        # guessing: NIC probing + DHCP can add several seconds of boot time.
        deadline = time.time() + 60
        while time.time() < deadline:
            try:
                if "[sh] prompt" in open(log, encoding="utf-8", errors="replace").read():
                    break
            except OSError:
                pass
            time.sleep(0.5)
        time.sleep(2.0)                    # let the prompt + about finish
        screen(mon, outdir, "01_boot")

        for step in script:
            cmdline, name, wait = step[0], step[1], step[2]
            page = step[3] if len(step) > 3 else True
            mon.type(cmdline)
            time.sleep(wait)
            screen(mon, outdir, name + "_a")
            if not page:
                continue
            # page through whatever is left ("-- More --"), then return to
            # the prompt (an empty command line is harmless)
            for i in range(2):
                mon.cmd("sendkey ret")
                time.sleep(0.6)
                screen(mon, outdir, "%s_p%d" % (name, i + 1))

        mon.cmd("quit")
    finally:
        time.sleep(0.5)
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
    print("done ->", outdir)
    return 0


SCRIPTS = {
    # short smoke: NIC probe + one nettest, then a real ACPI power off
    "quick": [
        ("nettest\n", "02_nettest", 25),
        ("shutdown\n", "03_shutdown", 6, False),
    ],
    "dns": [
        ("ping 10.0.2.2\n", "02_ping", 6),
        ("dns example.com\n", "03_dns", 12),
    ],
    "dns2": [
        ("dns example.com\n", "02_d1", 14),
        ("dns example.com\n", "03_d2", 10),
        ("dns bing.com\n", "04_d3", 14),
    ],
    "live": [
        ("hwinfo\n",  "02_hwinfo", 3),
        ("disk\n",    "03_disk",   3),
        ("ls /bin\n", "04_lsbin",  3),
    ],
    # blank SATA disk: empty partition table -> format, then use it
    "format": [
        ("disk\n",     "02_disk",      3),
        ("format\n",   "03_format",    3, False),
        ("y\n",        "04_formatted", 15, False),
        ("disk\n",     "05_disk2",     3),
        ("ls /bin\n",  "06_lsbin",     3),
    ],
    # format on a disk that rejects writes, then poke the shell
    "fmtfail": [
        ("format\n",   "02_format",  3, False),
        ("y\n",        "03_fmt",     8, False),
        ("pwd\n",      "04_pwd",     3),
        ("ls /\n",     "05_ls",     25),
        ("cd /dev\n",  "06_cd",     25),
        ("pwd\n",      "07_pwd",     3),
    ],
    # NIC / protocol stack check (driver probe, ARP, ICMP, DNS, DHCP)
    "net": [
        ("netdiag\n",       "02_netdiag", 3),
        ("ping 10.0.2.2\n", "03_ping",   6),
        ("dns example.com\n","04_dns",   8),
        ("nettest\n",       "05_nettest", 25),
    ],
    # TCP end-to-end: needs a host HTTP server on 10.0.2.2:8765
    "http": [
        ("curl http://10.0.2.2:8765/probe.txt\n", "02_curl", 12),
    ],
    # run the network self test twice: catches "first frame after init is lost"
    "dbl": [
        ("nettest\n", "02_t1", 25),
        ("nettest\n", "03_t2", 25),
    ],
    # format a disk, then immediately use the volume (4 GiB boundary case)
    "fmtuse": [
        ("format\n",   "02_format",  3, False),
        ("y\n",        "03_fmt",     25, False),
        ("cd /dev\n",  "04_cddev",   2),
        ("ls /\n",     "05_lsroot",  3),
        ("mkdir /t\n", "06_mkdir",   3),
    ],
    # full walk after format: root, /bin, new dir, new file
    "fmtafter": [
        ("format\n",   "02_format", 3, False),
        ("y\n",        "03_fmt",    25, False),
        ("ls /\n",     "04_lsroot", 3),
        ("ls /bin\n",  "05_lsbin",  3),
        ("cd /bin\n",  "06_cdbin",  2),
        ("ls\n",       "07_lsbin2", 3),
        ("mkdir /t\n", "08_mkdir",  3),
        ("ls /\n",     "09_lsroot2",3),
        ("cd /t\n",    "10_cdt",    2),
        ("touch a\n",  "11_touch",  3),
        ("ls\n",       "12_lsdir",  3),
    ],
    # filesystem commands on whatever storage is configured
    "fs": [
        ("pwd\n",        "02_pwd",     2),
        ("ls /\n",        "03_lsroot",  3),
        ("mkdir /t1\n",   "04_mkdir",   3),
        ("cd /t1\n",      "05_cd",      2),
        ("pwd\n",        "06_pwd2",    2),
        ("touch a.txt\n","07_touch",   3),
        ("ls\n",          "08_ls",      3),
        ("cd /dev\n",     "09_cddev",   2),
        ("pwd\n",        "10_pwd3",    2),
        ("ls\n",          "11_lsdev",   3),
    ],
    # NTFS p1 + FAT32 p2: boot mounts p2, then exercise mount N
    "mount": [
        ("pwd\n",     "02_pwd",   2),
        ("mount 1\n", "03_m1",    3),
        ("cd /bin\n", "04_cdbin", 3),
        ("mount 2\n", "05_m2",    3),
        ("ls /\n",     "06_ls",    3),
    ],
    # desktop on whatever storage is configured
    "desktop": [
        ("desktop\n",  "02_desktop", 6),
    ],
    # multi-disk + USB stick: list devices, format the stick, enter it
    "newfeat": [
        ("disk\n",            "02_disk",   4),
        ("ls /dev\n",         "03_dev",    4),
        ("usb\n",             "04_usb",    4),
        ("format 1\n",        "05_fmt",    3, False),
        ("y\n",               "06_yes",    3, False),
        ("y\n",               "07_tag",    30, False),
        ("ls /\n",            "08_root",   4),
        ("pwd\n",             "09_pwd",    3),
        ("cd /dev/hd1\n",     "10_cdusb",  5),
        ("pwd\n",             "11_pwd2",   3),
        ("ls\n",              "12_ls",     4),
        ("cd /dev/hd0\n",     "13_cdback", 5),
        ("pwd\n",             "14_pwd3",   3),
        ("disk\n",            "15_disk2",  4),
    ],
    # enter a disk that has no volume (blank), expect the hint
    "usbonly": [
        ("ls /dev\n",      "02_dev",     4),
        ("usb\n",          "03_usb",     4),
        ("disk\n",         "04_disk",    4),
    ],
    "cdblank": [
        ("ls /dev\n",      "02_dev",     4),
        ("cd /dev/hd1\n",  "03_cd",      4),
        ("format 1\n",     "04_fmt",     3, False),
        ("n\n",            "05_no",      3, False),
    ],
}
live = SCRIPTS["live"]

if __name__ == "__main__":
    sys.exit(main())
