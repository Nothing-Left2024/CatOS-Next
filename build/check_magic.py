import struct
d=open(r"I:\Files\CatOS-grub\build\disk_vmware.raw","rb").read()
part_lba=1; rsvd=32; nfats=2; fsz=8192; spc=8; bps=512
data_start=part_lba+rsvd+nfats*fsz
def cl_off(c): return (data_start+(c-2)*spc)*bps
for nm,cl,sz in [("HELLO.CE",6,4268),("DEMO.CE",12,4460),("GCC.CE",44,32324),("NASM.CE",36,32324),("LD.CE",52,32324)]:
    off=cl_off(cl); magic=d[off:off+4]
    print(f"{nm}: off={off} magic={magic} size_on_disk={sz}")
