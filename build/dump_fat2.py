import struct, sys
out = open(r"I:\Files\CatOS-grub\build\dump_fat2.log", "w")
def P(*a):
    print(*a, file=out, flush=True)
b = open(r"I:\Files\CatOS-grub\build\disk_raw.img", "rb").read()
P("raw", len(b))
mbr = b[0:512]
part_lba = struct.unpack("<I", mbr[454:458])[0]
P("part_lba", part_lba)
p = part_lba * 512
bps = struct.unpack("<H", b[p+11:p+13])[0]
spc = b[p+13]
rsvd = struct.unpack("<H", b[p+14:p+16])[0]
nfats = b[p+16]
fatsz = struct.unpack("<I", b[p+36:p+40])[0]
root_clus = struct.unpack("<I", b[p+44:p+48])[0]
first_data = p + (rsvd + nfats*fatsz) * bps
P("bps", bps, "spc", spc, "rsvd", rsvd, "nfats", nfats, "fatsz", fatsz, "root", root_clus)

def clus_lba(c): return first_data + (c-2)*spc*bps
def fat_off(e): return p + rsvd*bps + e*4
def fat_get(e): return struct.unpack("<I", b[fat_off(e):fat_off(e)+4])[0] & 0x0FFFFFFF
def read_clus(c): return b[clus_lba(c):clus_lba(c)+spc*bps]
def dent_clus(ent):
    lo = struct.unpack("<H", ent[26:28])[0]
    hi = struct.unpack("<H", ent[20:22])[0]
    return (hi << 16) | lo

data = read_clus(root_clus)
binclus = None
for i in range(0, len(data), 32):
    ent = data[i:i+32]
    if ent[0] == 0: break
    if ent[0] == 0xE5: continue
    attr = ent[11]
    if attr == 0x0F or (attr & 0x08): continue
    name = ent[0:11].decode("latin1").rstrip()
    clus = dent_clus(ent)
    if name == "BIN":
        binclus = clus
        P("BIN clus", clus)
        break
if not binclus:
    P("no BIN")
    out.close()
    raise SystemExit
data = read_clus(binclus)
for i in range(0, len(data), 32):
    ent = data[i:i+32]
    if ent[0] == 0: break
    if ent[0] == 0xE5: continue
    attr = ent[11]
    if attr == 0x0F or (attr & 0x08): continue
    name = ent[0:11].decode("latin1").rstrip()
    clus = dent_clus(ent)
    size = struct.unpack("<I", ent[28:32])[0]
    chain = []
    c = clus
    for _ in range(40):
        chain.append(c)
        n = fat_get(c)
        if n >= 0x0FFFFFF0 or n == 0: break
        c = n
    head = read_clus(clus)[:8].hex()
    P(name, "clus", clus, "size", size, "chain", len(chain), "head", head)
out.close()
