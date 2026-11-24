#!/usr/bin/env python3
"""inject_bin.py - install CatOS CE apps and developer docs into the
FAT32 disk image (disk.img) at /bin and /appdevelop.

usage: python inject_bin.py

Reads MBR/DBR/FAT32 geometry, locates (or creates) /bin and /appdevelop,
writes the .ce files and the API/format docs, updates both FAT copies.
Pure stdlib; designed for the 4 GiB sparse image.
"""
import math
import os
import struct

IMG = r"K:\Files\CatOS-grub\build\disk_raw4g.img"
EXTO = r"K:\Files\CatOS-grub\extapp"
S = 512

CE_FILES = [
    ("bin", "hello.ce", os.path.join(EXTO, "bin", "hello.ce")),
    ("bin", "calc.ce", os.path.join(EXTO, "bin", "calc.ce")),
    ("bin", "sysinfo.ce", os.path.join(EXTO, "bin", "sysinfo.ce")),
    ("bin", "demo.ce", os.path.join(EXTO, "bin", "demo.ce")),
    ("bin", "curl.ce", os.path.join(EXTO, "bin", "curl.ce")),
]

DOC_FILES = [
    ("appdevelop", "API.TXT", os.path.join(EXTO, "docs", "API.txt")),
    ("appdevelop", "CEFORMAT.TXT", os.path.join(EXTO, "docs", "CEFORMAT.txt")),
]

f = open(IMG, "r+b")


def rd(lba, n=1):
    f.seek(lba * S)
    return f.read(n * S)


def wr(lba, data):
    f.seek(lba * S)
    f.write(data)


# ---- geometry ------------------------------------------------------
mbr = rd(0)
pstart = plen = None
for i in range(4):
    e = mbr[446 + i * 16:446 + i * 16 + 16]
    if e[4] in (0x0B, 0x0C):
        pstart = struct.unpack("<I", e[8:12])[0]
        plen = struct.unpack("<I", e[12:16])[0]
        break
if pstart is None:
    raise SystemExit("no FAT32 partition in MBR")

dbr = rd(pstart)
bps = struct.unpack("<H", dbr[0x0B:0x0D])[0]
spc = dbr[0x0D]
rsvd = struct.unpack("<H", dbr[0x0E:0x10])[0]
nfat = dbr[0x10]
fatsz = struct.unpack("<I", dbr[0x24:0x28])[0]
rootc = struct.unpack("<I", dbr[0x2C:0x30])[0]
data_start = pstart + rsvd + nfat * fatsz
clu_sz = spc * S

print(f"geometry: start={pstart} spc={spc} rsvd={rsvd} nfats={nfat} "
      f"fatsz={fatsz} root={rootc} data_start={data_start}")

fat1 = bytearray(rd(pstart + rsvd, fatsz))
fat2_lba = pstart + rsvd + fatsz


def fat_get(c):
    return struct.unpack("<I", bytes(fat1[c * 4:c * 4 + 4]))[0] & 0x0FFFFFFF


def fat_set(c, v):
    off = c * 4
    cur = struct.unpack("<I", bytes(fat1[off:off + 4]))[0] & 0xF0000000
    fat1[off:off + 4] = struct.pack("<I", cur | (v & 0x0FFFFFFF))


def clus_lba(c):
    return data_start + (c - 2) * spc


def read_clus(c):
    return bytearray(rd(clus_lba(c), spc))


def write_clus(c, data):
    wr(clus_lba(c), data)


def free_cluster(c):
    while c >= 2 and fat_get(c) != 0x0FFFFFFF:
        nxt = fat_get(c)
        fat_set(c, 0)
        if nxt in (0x0FFFFFFF, 0):
            break
        c = nxt


def alloc_chain(n):
    """return list of n free clusters (FAT left as 0 until commit)."""
    out = []
    for c in range(2, 0x0FFFFFF0):
        if fat_get(c) == 0:
            out.append(c)
            if len(out) == n:
                return out
    raise SystemExit("no free clusters")


def commit_chain(chain):
    for i, c in enumerate(chain):
        fat_set(c, chain[i + 1] if i + 1 < len(chain) else 0x0FFFFFFF)


# ---- directory helpers --------------------------------------------
def iter_dir(c):
    """yield (index, entry bytes, is_free) for one directory cluster chain.
    Read first, check the chain end after each cluster (a single-cluster
    directory has FAT[c] == EOC, so the EOC check must not gate the
    first read)."""
    seen = set()
    while c >= 2 and c not in seen:
        seen.add(c)
        buf = read_clus(c)
        for i in range(0, len(buf), 32):
            en = bytes(buf[i:i + 32])
            nm0 = en[0]
            if nm0 == 0x00:
                yield i, en, True
                return
            yield i, en, nm0 == 0xE5
        nxt = fat_get(c)
        if nxt in (0x0FFFFFFF, 0):
            return
        c = nxt


def find_entry(dir_c, short11):
    for _, en, free in iter_dir(dir_c):
        if not free and en[:11] == short11:
            return en
    return None


def short_name(name):
    base, _, ext = name.partition(".")
    base = base.upper()[:8].ljust(8, " ")
    ext = ext.upper()[:3].ljust(3, " ")
    return (base + ext).encode("ascii")


def make_entry(short11, attr, cluster, size):
    e = bytearray(32)
    e[0:11] = short11
    e[11] = attr
    e[13] = 0x18          # crt seconds
    e[23] = 0x18          # lst access date (arbitrary)
    e[24:26] = struct.pack("<H", 0x00)   # hi cluster (written below)
    e[26:28] = struct.pack("<H", cluster & 0xFFFF)
    e[28:32] = struct.pack("<I", size)
    e[20:22] = struct.pack("<H", (cluster >> 16) & 0xFFFF)
    return e


def dir_clusters(c):
    """all clusters of a directory chain."""
    out = []
    seen = set()
    while c >= 2 and c not in seen:
        seen.add(c)
        out.append(c)
        nxt = fat_get(c)
        if nxt in (0x0FFFFFFF, 0):
            break
        c = nxt
    return out


def add_entry(dir_c, entry, replace_short=None):
    """insert entry into directory dir_c; extend the chain if full.
    If replace_short matches an existing entry, overwrite that slot."""
    cl = dir_clusters(dir_c)
    # pass 1: replace an existing entry (same short name)
    if replace_short:
        for c in cl:
            buf = read_clus(c)
            for i in range(0, len(buf), 32):
                en = bytes(buf[i:i + 32])
                if en[0] not in (0x00, 0xE5) and en[:11] == replace_short:
                    buf[i:i + 32] = entry
                    write_clus(c, buf)
                    return True
    # pass 2: first free slot (0x00 / 0xE5) in any cluster
    for c in cl:
        buf = read_clus(c)
        for i in range(0, len(buf), 32):
            en = bytes(buf[i:i + 32])
            if en[0] == 0x00 or en[0] == 0xE5:
                buf[i:i + 32] = entry
                write_clus(c, buf)
                return True
    # pass 3: extend the directory with one fresh cluster
    newc = alloc_chain(1)[0]
    write_clus(newc, bytearray(clu_sz))
    commit_chain([newc])
    fat_set(cl[-1], newc)
    buf = read_clus(newc)
    buf[0:32] = entry
    write_clus(newc, buf)
    return True


def dir_chain_tail(c):
    while True:
        n = fat_get(c)
        if n in (0x0FFFFFFF, 0):
            return c
        c = n


def write_file(dir_c, name, data):
    short = short_name(name)
    existing = find_entry(dir_c, short)
    if existing:
        oldc = struct.unpack("<H", existing[26:28])[0] | \
               (struct.unpack("<H", existing[20:22])[0] << 16)
        free_cluster(oldc)

    n = max(1, math.ceil(len(data) / clu_sz))
    chain = alloc_chain(n)
    for i, c in enumerate(chain):
        chunk = data[i * clu_sz:(i + 1) * clu_sz]
        write_clus(c, chunk + b"\x00" * (clu_sz - len(chunk)))
    commit_chain(chain)
    e = make_entry(short, 0x20, chain[0], len(data))
    add_entry(dir_c, e, replace_short=short)
    print(f"  wrote {dir_name_of(short)}/{name}: {len(data)} bytes, "
          f"clusters {chain[0]}..{chain[-1]}")


def ensure_dir(parent_c, name):
    """return cluster of directory `name` under parent_c, creating if absent."""
    short = short_name(name)
    ex = find_entry(parent_c, short)
    if ex:
        c = struct.unpack("<H", ex[26:28])[0] | \
            (struct.unpack("<H", ex[20:22])[0] << 16)
        print(f"  found /{name}: cluster {c}")
        return c
    c = alloc_chain(1)[0]
    write_clus(c, bytearray(clu_sz))
    commit_chain([c])
    e = make_entry(short, 0x10, c, 0)
    add_entry(parent_c, e)
    print(f"  created /{name}: cluster {c}")
    return c


def dir_name_of(short11):
    return short11[:8].decode("ascii").rstrip(" ")


# ---- main ----------------------------------------------------------
print("== installing CE apps and developer docs ==")
root = rootc
bin_c = ensure_dir(root, "bin")
dev_c = ensure_dir(root, "appdevelop")

for dirc, name, path in CE_FILES:
    d = bin_c if dirc == "bin" else dev_c
    with open(path, "rb") as fh:
        write_file(d, name, fh.read())

for dirc, name, path in DOC_FILES:
    d = bin_c if dirc == "bin" else dev_c
    with open(path, "rb") as fh:
        write_file(d, name, fh.read())

# flush both FAT copies
wr(pstart + rsvd, bytes(fat1))
wr(fat2_lba, bytes(fat1))
print("== FAT copies flushed ==")
f.close()
print("OK")
