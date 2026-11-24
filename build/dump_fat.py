# Parse disk.vhdx (fixed/vhd) FAT32 partition and dump the /bin entries.
# Uses qemu-img if the file is VHDX; assumes the image is a raw FAT32 disk
# with an MBR and one FAT32 partition.  We only READ.
import struct, subprocess, os, sys, tempfile

VHDX = r"I:\Files\CatOS-grub\disk.vhdx"
RAW = None

# VHDX has a dynamic footer; qemu-img can convert to raw in temp
def to_raw():
    tmp = os.path.join(tempfile.gettempdir(), "catos_disk.raw")
    if not os.path.exists(tmp):
        subprocess.check_call([
            r"D:\Tools\qemu\qemu-img.exe", "convert", "-O", "raw",
            VHDX, tmp])
    return tmp

def rd(f, off, n):
    f.seek(off); return f.read(n)

def main():
    raw = to_raw()
    print("raw size:", os.path.getsize(raw))
    with open(raw, "rb") as f:
        # MBR: partition table at 446, entries 16B
        mbr = rd(f, 0, 512)
        if mbr[510] != 0x55 or mbr[511] != 0xAA:
            print("no MBR signature"); return
        for i in range(4):
            e = mbr[446 + i*16 : 446 + i*16 + 16]
            typ = e[4]
            if typ in (0x0B, 0x0C):
                start = struct.unpack("<I", e[8:12])[0]
                nsec  = struct.unpack("<I", e[12:16])[0]
                print("part %d type=0x%02X start=%d sectors=%d" % (i, typ, start, nsec))
                break
        else:
            print("no FAT32 partition"); return
        # DBR
        dbr = rd(f, start*512, 512)
        bps  = struct.unpack("<H", dbr[11:13])[0]
        spc  = dbr[13]
        rsvd = struct.unpack("<H", dbr[14:16])[0]
        nfat = dbr[16]
        fatsz = struct.unpack("<I", dbr[36:40])[0]
        rootclus = struct.unpack("<I", dbr[44:48])[0]
        print("bps=%d spc=%d rsvd=%d nfat=%d fatsz=%d rootclus=%d" %
              (bps, spc, rsvd, nfat, fatsz, rootclus))
        data_start = start + rsvd + nfat * fatsz
        def clus_lba(c): return data_start + (c - 2) * spc
        def rd_clus(c):
            return rd(f, clus_lba(c) * 512, spc * bps)
        # read FAT into memory (first FAT)
        fat_off = (start + rsvd) * 512
        fat_bytes = rd(f, fat_off, fatsz * 512)
        def fat_get(c):
            if c < 2 or c*4+4 > len(fat_bytes): return 0x0FFFFFFF
            v = struct.unpack("<I", fat_bytes[c*4:c*4+4])[0]
            return v & 0x0FFFFFFF
        def is_eoc(v): return v >= 0x0FFFFFF8
        # walk a directory given its cluster, collecting entries
        def walk_dir(clus, depth=0):
            out = []
            seen = set()
            c = clus
            while True:
                if c < 2 or c in seen: break
                seen.add(c)
                buf = rd_clus(c)
                for off in range(0, len(buf), 32):
                    ent = buf[off:off+32]
                    nm = ent[0:11]
                    if nm[0] == 0x00: break
                    if nm[0] == 0xE5: continue
                    attr = ent[11]
                    if attr == 0x0F: continue
                    if attr & 0x08: continue
                    csize = struct.unpack("<I", ent[28:32])[0]
                    cl = struct.unpack("<H", ent[26:28])[0]
                    ch = struct.unpack("<H", ent[20:22])[0]
                    cluster = (ch << 16) | cl
                    out.append((nm.decode('latin1'), attr, cluster, csize))
                nxt = fat_get(c)
                if is_eoc(nxt) or nxt == 0: break
                c = nxt
            return out
        # root
        root_entries = walk_dir(rootclus)
        print("root entries:", [(n, a, c, s) for n, a, c, s in root_entries if n.strip()])
        # find BIN dir
        bindir = None
        for n, a, c, s in root_entries:
            if n.strip() == b'BIN'.decode('latin1') and (a & 0x10):
                bindir = c
        if not bindir:
            print("no BIN dir"); return
        bins = walk_dir(bindir)
        for n, a, c, s in bins:
            nm = n.strip()
            if nm and nm != '..' and nm != '.':
                print("BIN %r attr=0x%02X clus=%d size=%d" % (nm, a, c, s))
                if 'NASM' in nm.upper():
                    # dump first 32 bytes of file data
                    first = rd_clus(c)[:32]
                    print("   first bytes:", first.hex())

main()
