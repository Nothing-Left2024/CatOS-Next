# list_bin.py - recursively list FAT32 dirs and report /bin/*.ce sizes on disk_raw.img
import struct, sys

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"
part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

f = open(IMG, "rb")

def rd_lba(lba, n):
    f.seek(lba * bps); return f.read(n * bps)

def clus_lba(c):
    return data_start + (c - 2) * spc

def read_fat(e):
    f.seek(fat_start + e * 4); return struct.unpack("<I", f.read(4))[0] & 0x0FFFFFFF

def chain(c):
    out = []
    while c >= 2 and c < 0x0FFFFFF7:
        out.append(c); n = read_fat(c)
        if n == c: break
        c = n
        if len(out) > 4096: break
    return out

def list_dir(c):
    data = b"".join(rd_lba(clus_lba(x), spc) for x in chain(c))
    ents = []
    for i in range(0, len(data), 32):
        ent = data[i:i+32]
        if ent[0] == 0x00: break
        if ent[0] == 0xE5: continue
        attr = ent[11]
        if attr & 0x10:  # directory
            name = ent[:8].decode("latin1").rstrip(" ")
            lo = struct.unpack("<H", ent[26:28])[0]
            hi = struct.unpack("<H", ent[20:22])[0]
            ents.append(("DIR", name, hi << 16 | lo, 0))
        elif attr & 0x20:
            n8 = ent[:8].decode("latin1").rstrip(" ")
            n3 = ent[8:11].decode("latin1").rstrip(" ")
            name = n8 + ("." + n3 if n3 else "")
            lo = struct.unpack("<H", ent[26:28])[0]
            hi = struct.unpack("<H", ent[20:22])[0]
            size = struct.unpack("<I", ent[28:32])[0]
            ents.append(("FILE", name, hi << 16 | lo, size))
    return ents

def walk(c, prefix):
    for kind, name, cc, size in list_dir(c):
        if kind == "DIR" and name not in (".", ".."):
            print("%s%s/ (clus=%d)" % (prefix, name, cc))
            walk(cc, prefix + "  ")
        else:
            print("%s%-16s clus=%-5d size=%d" % (prefix, name, cc, size))

walk(2, "")
f.close()
