# inject.py - generic FAT32 root-dir injector for CatOS raw image.
# usage: python inject.py <NAME> <content_file>
# The directory entry must already exist (created by `touch NAME` in CatOS).
import struct, sys, os

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"
part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

def clus_lba(c):
    return data_start + (c - 2) * spc

def name83(fn):
    base, _, ext = fn.rpartition(".")
    if not base:
        base, ext = ext, ""
    n = (base.upper()[:8].ljust(8) + ext.upper()[:3].ljust(3)).encode("latin1")
    return n

def show_name(n83):
    o = ""
    for i in range(8):
        if n83[i] == 0x20: break
        o += chr(n83[i]).lower()
    ext = ""
    for i in range(8, 11):
        if n83[i] == 0x20: break
        ext += chr(n83[i]).lower()
    return o + (("." + ext) if ext else "")

def read_fat(f, e):
    f.seek(fat_start + e * 4)
    return struct.unpack("<I", f.read(4))[0] & 0x0FFFFFFF

def write_fat(f, e, v):
    f.seek(fat_start + e * 4)
    f.write(struct.pack("<I", v & 0x0FFFFFFF))

def main():
    target, content_path = sys.argv[1], sys.argv[2]
    data = open(content_path, "rb").read()
    n83 = name83(target)
    with open(IMG, "r+b") as f:
        root_lba = clus_lba(2)
        f.seek(root_lba * bps)
        dirbuf = bytearray(f.read(spc * bps))
        off = None
        for i in range(0, len(dirbuf), 32):
            ent = dirbuf[i:i+11]
            if ent[0] == 0x00:
                break
            if ent[0] == 0xE5 or (dirbuf[i+11] & 0x18):
                continue
            if bytes(ent) == n83:
                off = i
                break
        if off is None:
            print("ERROR: entry not found:", target, "(touch it in CatOS first)")
            sys.exit(1)
        lo = struct.unpack("<H", dirbuf[off+26:off+28])[0]
        hi = struct.unpack("<H", dirbuf[off+20:off+22])[0]
        cl = hi << 16 | lo
        if cl < 2:
            # allocate first free cluster
            cl = None
            for c in range(2, 40000):
                if read_fat(f, c) == 0:
                    cl = c; break
            if cl is None:
                print("ERROR: no free cluster"); sys.exit(1)
            dirbuf[off+20:off+22] = struct.pack("<H", (cl >> 16) & 0xFFFF)
            dirbuf[off+26:off+28] = struct.pack("<H", cl & 0xFFFF)
            write_fat(f, cl, 0x0FFFFFF8)
        # clear old chain beyond single cluster if present; this tool writes
        # single-cluster files (sources < 4 KiB).
        dirbuf[off+28:off+32] = struct.pack("<I", len(data))
        f.seek(root_lba * bps)
        f.write(bytes(dirbuf))
        f.seek(clus_lba(cl) * bps)
        f.write(data + b"\x00" * (spc * bps - len(data)))
        print("wrote", target, "=", len(data), "bytes, cluster", cl)

if __name__ == "__main__":
    main()
