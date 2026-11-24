import struct

path = r"I:\Files\CatOS-grub\build\disk_vmware.raw"
data = open(path, "rb").read()
print("raw bytes:", len(data))

b = data[0:512]
magic = struct.unpack_from("<H", b, 510)[0]
print("sector0 magic=0x%04x" % magic)

# Find partition
part_lba = 0
if magic == 0xAA55:
    ptype = b[446+4]
    if ptype != 0:
        part_lba = struct.unpack_from("<I", b, 446+8)[0]
        print("MBR partition type=0x%02x part_lba=%d" % (ptype, part_lba))
    else:
        print("no partition, superfloppy")

pb = data[part_lba*512:part_lba*512+512]
bps = struct.unpack_from("<H", pb, 11)[0]
spc = pb[13]
rsvd = struct.unpack_from("<H", pb, 14)[0]
nfats = pb[16]
fsz32 = struct.unpack_from("<I", pb, 36)[0]
root_cluster = struct.unpack_from("<I", pb, 44)[0]
print(f"bps={bps} spc={spc} rsvd={rsvd} nfats={nfats} fsz={fsz32} root_cl={root_cluster}")

fat_start = part_lba + rsvd
data_start = part_lba + rsvd + nfats*fsz32
print(f"fat_start_sector={fat_start} data_start_sector={data_start}")

def cluster_to_sector(c):
    return data_start + (c-2)*spc

def read_chain(cl):
    out=b""; c=cl; seen=set()
    while 2<=c<0x0FFFFFF8 and c not in seen:
        seen.add(c)
        off=cluster_to_sector(c)*bps
        out+=data[off:off+spc*bps]
        nxt=struct.unpack_from("<I",data,fat_start*bps+c*4)[0]&0x0FFFFFFF
        c=nxt
    return out

def list_dir(cl, depth=0):
    d=read_chain(cl); i=0; res=[]
    while i+32<=len(d):
        e=d[i:i+32]
        if e[0]==0x00: break
        if e[0]==0xE5: i+=32; continue
        attr=e[11]
        if attr==0x0F: i+=32; continue
        if attr & 0x10:
            nm=e[0:11].decode('ascii','replace').replace('\x00','')
            cl2=(struct.unpack_from("<H",e,20)[0])<<16|struct.unpack_from("<H",e,26)[0]
            if nm not in ('.          ','..         '):
                res.append(("DIR",nm,cl2))
        else:
            nm=e[0:8].decode('ascii','replace').strip()+"."+e[8:11].decode('ascii','replace').strip()
            sz=struct.unpack_from("<I",e,28)[0]
            cl2=(struct.unpack_from("<H",e,20)[0])<<16|struct.unpack_from("<H",e,26)[0]
            res.append(("FILE",nm,sz,cl2))
        i+=32
    return res

print("\n=== ROOT ===")
root=list_dir(root_cluster)
for e in root:
    print(e)

# Find /bin directory
for e in root:
    if e[0]=="DIR" and e[1].strip().lower()=="bin":
        print("\n=== /bin ===")
        for f in list_dir(e[2]):
            print(f)
