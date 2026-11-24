# write_demo.py - inject demo.c content into the FAT32 raw image.
# DEMO.C entry must already exist (created by `touch demo.c` in CatOS).
# Allocates the first free cluster, writes the C source, updates the entry.
import struct, sys

IMG = r"I:\Files\CatOS-grub\build\disk_raw.img"

part_lba, bps, spc, rsvd, nfats, fatsz = 1, 512, 8, 32, 2, 8192
data_start = part_lba + (rsvd + nfats * fatsz)
fat_start = part_lba * bps + rsvd * bps

DEMO = b"int main() {\n    int x;\n    x = add(30, 12);\n    print_int(x);\n    return 0;\n}\n\nint add(int a, int b) {\n    return a + b;\n}\n"

def clus_lba(c):
    return data_start + (c - 2) * spc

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

with open(IMG, "r+b") as f:
    root_lba = clus_lba(2)
    f.seek(root_lba * bps)
    dirbuf = bytearray(f.read(spc * bps))
    demo_off = None
    for i in range(0, len(dirbuf), 32):
        name = dirbuf[i:i+11]
        if name[0] == 0x00:
            break
        if name[0] == 0xE5 or (dirbuf[i+11] & 0x18):
            continue
        if show_name(bytes(name)) == "demo.c":
            demo_off = i
    print("demo_off:", demo_off)
    if demo_off is None:
        print("ERROR: demo.c entry not found (run 'touch demo.c' first)"); sys.exit(1)
    # find a free cluster (FAT entry == 0), scanning from cluster 2
    free = None
    for c in range(2, 4000):
        if read_fat(f, c) == 0:
            free = c
            break
    if free is None:
        print("ERROR: no free cluster"); sys.exit(1)
    print("free cluster:", free)
    cl = free
    dirbuf[demo_off+20:demo_off+22] = struct.pack("<H", (cl >> 16) & 0xFFFF)
    dirbuf[demo_off+26:demo_off+28] = struct.pack("<H", cl & 0xFFFF)
    dirbuf[demo_off+28:demo_off+32] = struct.pack("<I", len(DEMO))
    # mark cluster as EOC in FAT
    write_fat(f, cl, 0x0FFFFFF8)
    f.seek(root_lba * bps)
    f.write(bytes(dirbuf))
    # write demo content into the cluster
    f.seek(clus_lba(cl) * bps)
    f.write(DEMO + b"\x00" * (spc * bps - len(DEMO)))
    print("wrote demo.c:", len(DEMO), "bytes into cluster", cl)
