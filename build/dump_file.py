# Dump a file's raw bytes from the FAT32 raw image (root/BIN hierarchy).
import struct, sys

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"
TARGET = sys.argv[1] if len(sys.argv) > 1 else "DEMO    ASM"

part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

def rd_lba(lba, n):
    with open(IMG, "rb") as f:
        f.seek(lba * bps)
        return f.read(n * bps)

def clus_lba(c):
    return data_start + (c - 2) * spc

def read_fat(e):
    off = fat_start + e * 4
    with open(IMG, "rb") as f:
        f.seek(off)
        return struct.unpack("<I", f.read(4))[0] & 0x0FFFFFFF

def list_dir(c):
    data = rd_lba(clus_lba(c), spc)
    ents = []
    for i in range(0, len(data), 32):
        ent = data[i:i+32]
        if ent[0] == 0x00:
            break
        if ent[0] == 0xE5 or (ent[11] & 0x10):
            continue
        name = ent[:8].decode("latin1").rstrip(" ") + "." + ent[8:11].decode("latin1").rstrip(" ")
        lo = struct.unpack("<H", ent[26:28])[0]
        hi = struct.unpack("<H", ent[20:22])[0]
        size = struct.unpack("<I", ent[28:32])[0]
        ents.append((name, hi << 16 | lo, size))
    return ents

def find(path_parts, c):
    for p in path_parts:
        found = None
        for name, cc, size in list_dir(c):
            if name.upper() == p.upper():
                found = (cc, size)
                break
        if not found:
            print("not found:", p)
            return None
        c = found[0]
    return found

# target: TARGET in root
cc, size = find([TARGET], 2)
print("%s cluster=%d size=%d" % (TARGET, cc, size))
chain = []
c = cc
while c >= 2 and c < 0x0FFFFFF7:
    chain.append(c)
    n = read_fat(c)
    if n == c:
        break
    c = n
    if len(chain) > 64:
        break
print("chain:", chain)
data = b"".join(rd_lba(clus_lba(c), spc) for c in chain)[:size]
print("first 300 bytes:")
print(repr(data[:300]))
print("last 40 bytes:")
print(repr(data[-40:]))
print("contains NUL:", b"\x00" in data)
print("line count:", data.count(b"\n"))
