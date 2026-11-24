# List FAT32 root directory and dump a requested file's text.
import struct, sys, os

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"
part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

f = open(IMG, "rb")

def rd_lba(lba, n):
    f.seek(lba * bps)
    return f.read(n * bps)

def clus_lba(c):
    return data_start + (c - 2) * spc

def read_fat(e):
    f.seek(fat_start + e * 4)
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

print("=== root entries ===")
root = list_dir(2)
for name, cc, size in root:
    print("%-16s clus=%-5d size=%d" % (name, cc, size))

target = sys.argv[1] if len(sys.argv) > 1 else None
if target:
    for name, cc, size in root:
        if name.upper() == target.upper():
            chain = []
            c = cc
            while c >= 2 and c < 0x0FFFFFF7:
                chain.append(c)
                n = read_fat(c)
                if n == c:
                    break
                c = n
                if len(chain) > 256:
                    break
            data = b"".join(rd_lba(clus_lba(x), spc) for x in chain)[:size]
            print("\n=== %s (size=%d, chain=%s) ===" % (name, size, chain))
            print(data.decode("latin1", errors="replace"))
            break
    else:
        print("\nnot found:", target)
f.close()
