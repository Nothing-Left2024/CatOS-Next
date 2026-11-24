# inject_batch.py - map local .c cases onto the guest raw disk root entries 1.c..6.c.
# Reuses existing directory entries (created by `touch` in CatOS); allocates a
# free cluster if the entry currently has none. Single cluster (<4 KiB).
import struct, sys, os

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"
CASE_DIR = r"I:\Files\CatOS-grub\build\host\o1_cases"
part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

def clus_lba(c):
    return data_start + (c - 2) * spc

def name83(fn):
    base, _, ext = fn.rpartition(".")
    if not base:
        base, ext = ext, ""
    return (base.upper()[:8].ljust(8) + ext.upper()[:3].ljust(3)).encode("latin1")

def read_fat(f, e):
    f.seek(fat_start + e * 4); return struct.unpack("<I", f.read(4))[0] & 0x0FFFFFFF

def write_fat(f, e, v):
    f.seek(fat_start + e * 4); f.write(struct.pack("<I", v & 0x0FFFFFFF))

# map guest entry name -> local case base name
MAP = {
    "1.c": "a_basic_call",
}

def inject(f, target, data):
    n83 = name83(target)
    root_lba = clus_lba(2)
    f.seek(root_lba * bps)
    dirbuf = bytearray(f.read(spc * bps))
    off = None
    for i in range(0, len(dirbuf), 32):
        ent = dirbuf[i:i+11]
        if ent[0] == 0x00: break
        if ent[0] == 0xE5 or (dirbuf[i+11] & 0x18): continue
        if bytes(ent) == n83:
            off = i; break
    if off is None:
        print("ERROR entry not found:", target); return False
    lo = struct.unpack("<H", dirbuf[off+26:off+28])[0]
    hi = struct.unpack("<H", dirbuf[off+20:off+22])[0]
    cl = hi << 16 | lo
    if cl < 2:
        cl = None
        for c in range(2, 40000):
            if read_fat(f, c) == 0: cl = c; break
        if cl is None: print("ERROR no free cluster"); return False
        dirbuf[off+20:off+22] = struct.pack("<H", (cl >> 16) & 0xFFFF)
        dirbuf[off+26:off+28] = struct.pack("<H", cl & 0xFFFF)
        write_fat(f, cl, 0x0FFFFFF8)
    dirbuf[off+28:off+32] = struct.pack("<I", len(data))
    f.seek(root_lba * bps); f.write(bytes(dirbuf))
    f.seek(clus_lba(cl) * bps); f.write(data + b"\x00" * (spc * bps - len(data)))
    print("wrote", target, "=", len(data), "B cluster", cl)
    return True

with open(IMG, "r+b") as f:
    for target, base in MAP.items():
        src = os.path.join(CASE_DIR, base + ".c")
        if not os.path.exists(src):
            print("MISSING", src); continue
        data = open(src, "rb").read()
        inject(f, target, data)
