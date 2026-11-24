# dump_dir.py <img> <cluster>  - dump directory entries of one cluster chain
import struct, sys, os
path=sys.argv[1]; want=int(sys.argv[2])
f=open(path,"rb")
mbr=f.read(512)
part=1
dbr_off=part*512
f.seek(dbr_off); dbr=f.read(512)
bps=struct.unpack("<H",dbr[11:13])[0]; spc=dbr[13]
rsvd=struct.unpack("<H",dbr[14:16])[0]; nfats=dbr[16]
fatsz=struct.unpack("<I",dbr[36:40])[0]; root=struct.unpack("<I",dbr[44:48])[0]
data_start=part+rsvd+nfats*fatsz; fat_start=part+rsvd
max_clus=fatsz*512//4
print("spc=%d fatsz=%d data_start=%d root=%d" % (spc,fatsz,data_start,root))
def clus_lba(c): return data_start+(c-2)*spc
def read_fat(e):
    f.seek(fat_start*512+e*4); return struct.unpack("<I",f.read(4))[0]&0x0FFFFFFF
def decode(ent):
    n=ent[:8].decode("latin1","replace").rstrip(" ")
    x=ent[8:11].decode("latin1","replace").rstrip(" ")
    return n+("."+x if x else "")
c=want; chain=[]
while c>=2 and c<0x0FFFFFF8 and c not in chain:
    chain.append(c); n=read_fat(c)
    if n==c: break
    c=n
    if len(chain)>16: break
print("chain=",chain)
for cc in chain:
    f.seek(clus_lba(cc)*512); data=f.read(spc*512)
    per=spc*512//32
    for i in range(per):
        ent=data[i*32:(i+1)*32]
        if ent[0]==0:
            print("[%d] END 0x00" % i); sys.exit()
        if ent[0]==0xE5:
            print("[%d] DELETED" % i); continue
        if ent[11]==0x0F:
            print("[%d] LFN" % i); continue
        if ent[11]&0x08:
            print("[%d] VOLUME" % i); continue
        lo=struct.unpack("<H",ent[26:28])[0]; hi=struct.unpack("<H",ent[20:22])[0]
        size=struct.unpack("<I",ent[28:32])[0]
        print("[%2d] %-14s attr=%02X clus=%-5d size=%d" % (i,decode(ent),ent[11],hi<<16|lo,size))
