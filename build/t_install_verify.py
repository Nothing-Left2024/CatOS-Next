"""Install CatOS onto a raw disk from the ISO, then report the on-disk state.

Runs headless in QEMU with an AHCI (SATA) disk, which is what the user's
VMware setup presents.  Completion is detected by polling the FAT32 root
directory on the image itself (SYSTEM.TXT with a non-zero size is written
last), because the setup panel draws in graphics mode and never touches the
text VGA buffer.

Usage:
  python build/t_install_verify.py <disk.img> [--ide]
"""
import os
import socket
import struct
import subprocess
import sys
import time

QEMU = r"F:\Tools\qemu\qemu-system-i386.exe"
ISO = "catos.iso"
LOG = "build/inst_verify.log"
PORT = 4700


def fat_report(path):
    """Return (ok, lines) by walking the FAT32 volume the installer made."""
    out = []
    with open(path, 'rb') as f:
        f.seek(446 + 8)
        ps = struct.unpack('<I', f.read(4))[0]
        f.seek(446 + 12)
        plen = struct.unpack('<I', f.read(4))[0]
        f.seek(ps * 512)
        b = f.read(512)
        bps = struct.unpack_from('<H', b, 11)[0]
        spc = b[13]
        rsv = struct.unpack_from('<H', b, 14)[0]
        nfat = b[16]
        fatsz = struct.unpack_from('<I', b, 36)[0]
        root = struct.unpack_from('<I', b, 0x2C)[0]
        tot32 = struct.unpack_from('<I', b, 32)[0]
        boot_sig = b[0x42]
        fs_type = b[0x52:0x5A]
        out.append("BPB: spc=%d rsv=%d nfat=%d fatsz=%d root=%d tot32=%d"
                   % (spc, rsv, nfat, fatsz, root, tot32))
        out.append("ext BPB: boot_sig=0x%02x type=%r  standard=%s"
                   % (boot_sig, fs_type,
                      "YES" if boot_sig == 0x29 and fs_type == b'FAT32   ' else "NO"))
        data_sec = rsv + nfat * fatsz

        def rd(off, n):
            f.seek(off)
            return f.read(n)

        def clus_off(n):
            return ps * 512 + (data_sec + (n - 2) * spc) * bps

        def fat_next(n):
            return struct.unpack('<I', rd(ps * 512 + rsv * bps + n * 4, 4))[0] & 0x0FFFFFFF

        def chain(n, lim=200):
            buf = b''
            seen = set()
            while 2 <= n < 0x0FFFFFF8 and n not in seen and len(seen) < lim:
                seen.add(n)
                buf += rd(clus_off(n), spc * bps)
                n = fat_next(n)
            return buf

        rootbuf = chain(root)
        names = []
        for i in range(0, len(rootbuf), 32):
            e = rootbuf[i:i + 32]
            if e[0] == 0:
                break
            if e[0] == 0xE5 or e[11] == 0x0F:
                continue
            nm = (e[0:8].decode('latin1').rstrip() + '.' +
                  e[8:11].decode('latin1').rstrip()).strip('.')
            names.append((nm, e[11], struct.unpack_from('<I', e, 28)[0]))
        out.append("root entries: %d -> %s" % (len(names),
                                               ", ".join(n[0] for n in names)))
        bin_clus = None
        for nm, attr, sz in names:
            if nm.upper() == "BIN":
                for i in range(0, len(rootbuf), 32):
                    e = rootbuf[i:i + 32]
                    if e[0:8].rstrip() == b'BIN':
                        bin_clus = (struct.unpack_from('<H', e, 20)[0] << 16) | \
                                   struct.unpack_from('<H', e, 26)[0]
        if bin_clus:
            bb = chain(bin_clus)
            n = 0
            for i in range(0, len(bb), 32):
                e = bb[i:i + 32]
                if e[0] == 0:
                    break
                if e[0] == 0xE5 or e[11] == 0x0F:
                    continue
                n += 1
            out.append("/bin entries: %d" % n)
        # install completion marker
        sys_txt = None
        for nm, attr, sz in names:
            if nm.upper().startswith("SYSTEM"):
                sys_txt = sz
        out.append("SYSTEM.TXT size: %s" % sys_txt)
        vol = struct.unpack_from('<I', b, 32)[0]
        kl = ps + vol
        f.seek(kl * 512)
        magic = struct.unpack('<I', f.read(4))[0]
        out.append("kernel lba=%d magic=0x%08x %s"
                   % (kl, magic, "OK" if magic == 0x1BADB002 else "MISSING"))
    return out


def main():
    disk = sys.argv[1]
    use_ide = '--ide' in sys.argv
    if use_ide:
        drive = ["-drive", "file=%s,format=raw,if=ide,index=0,media=disk" % disk]
    else:
        drive = ["-drive", "file=%s,format=raw,if=none,id=d0" % disk,
                 "-device", "ich9-ahci,id=ahci0",
                 "-device", "ide-hd,drive=d0,bus=ahci0.0"]
    if os.path.exists(LOG):
        os.remove(LOG)
    p = subprocess.Popen([QEMU, "-m", "256", "-display", "none", "-nic", "none",
                          "-cdrom", ISO] + drive + ["-boot", "order=d",
                          "-serial", "file:" + LOG,
                          "-monitor", "tcp:127.0.0.1:%d,server,nowait" % PORT],
                         stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    def ser():
        try:
            return open(LOG, errors='replace').read()
        except OSError:
            return ""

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
        while time.time() - t0 < 60 and "[sh] prompt" not in ser():
            time.sleep(0.5)
        print("shell ready after %.0fs" % (time.time() - t0))

        for ch in "install":
            s.sendall(("sendkey %s\n" % ch).encode())
            time.sleep(0.1)
        s.sendall(b"sendkey ret\n")
        time.sleep(3.0)
        s.sendall(b"sendkey ret\n")

        # Poll the image: SYSTEM.TXT is the last thing do_install() writes.
        done = False
        t0 = time.time()
        while time.time() - t0 < 240:
            time.sleep(3)
            try:
                rep = fat_report(disk)
            except Exception:
                continue
            if any(l.startswith("SYSTEM.TXT size: ") and l.split()[-1] not in ("None", "0")
                   for l in rep):
                done = True
                break
        print("install finished: %s (%.0fs)" % (done, time.time() - t0))
        s.sendall(b"quit\n")
    finally:
        time.sleep(0.3)
        try:
            p.terminate()
            p.wait(timeout=5)
        except Exception:
            p.kill()

    print("=== on-disk report ===")
    for line in fat_report(disk):
        print("  " + line)


if __name__ == '__main__':
    main()
