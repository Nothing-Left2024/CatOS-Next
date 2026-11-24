# diag_vhd.py - parse dynamic VHD: skip metadata, parse embedded FAT32 volume
import struct, sys, os
path = sys.argv[1]
f = open(path, "rb")
f.seek(-512, 2)
foot = f.read(512)
doff = struct.unpack(">Q", foot[8:16])[0]
print("VHD data offset =", doff, "bytes")

def rd(lba, n=1):
    f.seek(doff + lba * 512)
    return f.read(n * 512)

mbr = rd(0)
print("MBR sig:", hex(mbr[510]), hex(mbr[511]))
part = None
for i in range(4):
    e = mbr[446+i*16:462+i*16]
    ptype = e[4]; pstart = struct.unpack("<I", e[8:12])[0]; psize = struct.unpack("<I", e[12:16])[0]
    if ptype or pstart:
        print("part %d boot=%02X type=%02X start=%d size=%d" % (i, e[0], ptype, pstart, psize))
        if ptype in (0x0B, 0x0C) and part is None:
            part = pstart

if part is None:
    f.close(); sys.exit()

dbr = rd(part)
print("DBR sig:", hex(dbr[510]), hex(dbr[511]))
bps = struct.unpack("<H", dbr[11:13])[0]
spc = dbr[13]
rsvd = struct.unpack("<H", dbr[14:16])[0]
nfats = dbr[16]
fatsz = struct.unpack("<I", dbr[36:40])[0]
total32 = struct.unpack("<I", dbr[32:36])[0]
root = struct.unpack("<I", dbr[44:48])[0]
print("bps=%d spc=%d rsvd=%d nfats=%d fatsz=%d total32=%d root=%d" %
      (bps, spc, rsvd, nfats, fatsz, total32, root))
data_start = part + rsvd + nfats * fatsz
fat_start = part + rsvd
max_clus = fatsz * 512 // 4
print("data_start=%d max_clus=%d" % (data_start, max_clus))

def clus_lba(c): return data_start + (c - 2) * spc
def read_fat(e):
    f.seek(doff + fat_start * 512 + e * 4)
    return struct.unpack("<I", f.read(4))[0] & 0x0FFFFFFF

free = used = 0
for c in range(3, max_clus):
    v = read_fat(c)
    if v == 0: free += 1
    elif v < 0x0FFFFFF8: used += 1
print("free clusters=%d used(chain)=%d" % (free, used))

def decode(ent):
    n = ent[:8].decode("latin1","replace").rstrip(" ")
    x = ent[8:11].decode("latin1","replace").rstrip(" ")
    return n + ("."+x if x else "")

def list_dir(c, label):
    chain=[]
    while c>=2 and c<0x0FFFFFF8 and c not in chain:
        chain.append(c); n=read_fat(c)
        if n==c: break
        c=n
        if len(chain)>32: break
    print("\n=== %s chain=%s ===" % (label, chain))
    for cc in chain:
        data = rd(clus_lba(cc), spc)
        per = spc*512//32
        for i in range(per):
            ent=data[i*32:(i+1)*32]
            if ent[0]==0:
                print("[%d] END 0x00" % i); return None
            if ent[0]==0xE5:
                print("[%d] DELETED" % i); continue
            if ent[11]==0x0F:
                print("[%d] LFN" % i); continue
            if ent[11]&0x08:
                print("[%d] VOLUME" % i); continue
            lo=struct.unpack("<H",ent[26:28])[0]; hi=struct.unpack("<H",ent[20:22])[0]
            size=struct.unpack("<I",ent[28:32])[0]
            print("[%d] %-14s attr=%02X clus=%-5d size=%d" % (i,decode(ent),ent[11],hi<<16|lo,size))
    return None

list_dir(root, "ROOT")
