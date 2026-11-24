# dump a file under /bin from the raw FAT32 image
import struct, sys

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"
TARGET = sys.argv[1] if len(sys.argv) > 1 else "hello.ce"

part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

def clus_lba(c): return data_start + (c - 2) * spc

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

def read_dir(f, lba):
    f.seek(lba * bps)
    return f.read(spc * bps)

with open(IMG, "rb") as f:
    root = read_dir(f, clus_lba(2))
    bin_clus = None
    for i in range(0, len(root), 32):
        name = root[i:i+11]
        if name[0] == 0x00: break
        if name[0] == 0xE5 or (root[i+11] & 0x0F) == 0x0F or (root[i+11] & 0x08): continue
        if show_name(bytes(name)) == "bin":
            bin_clus = struct.unpack("<H", root[i+26:i+28])[0]
            break
    if bin_clus is None:
        print("no /bin dir"); sys.exit(1)
    # read the bin directory (assume 1 cluster)
    d = read_dir(f, clus_lba(bin_clus))
    target = TARGET.lower()
    entry = None
    for i in range(0, len(d), 32):
        name = d[i:i+11]
        if name[0] == 0x00: break
        if name[0] == 0xE5 or (d[i+11] & 0x0F) == 0x0F or (d[i+11] & 0x08): continue
        if show_name(bytes(name)).lower() == target:
            entry = i
            break
    if entry is None:
        print("not found in /bin:", TARGET); sys.exit(1)
    clus = struct.unpack("<H", d[entry+20:entry+22])[0] << 16 | struct.unpack("<H", d[entry+26:entry+28])[0]
    size = struct.unpack("<I", d[entry+28:entry+32])[0]
    print("cluster:", clus, "size:", size)
    data = bytearray()
    while clus < 0x0FFFFFF8:
        f.seek(clus_lba(clus) * bps)
        data += f.read(spc * bps)
        clus = read_fat(f, clus)
    data = bytes(data[:size])
    print("read bytes:", len(data))
    print("head 32:", data[:32].hex())
    print("tail 32:", data[-32:].hex())
