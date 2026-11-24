import struct
B = 2048
d = open(r'K:\Files\CatOS-grub\build\catos_work.iso', 'rb').read()
# find KERNEL.BIN and GRUB.CFG records in directory tree
# root dir @19
def scan_dir(lba, depth=0):
    off = 0
    entries = []
    while off < B:
        l = d[B*lba+off]
        if l == 0:
            break
        r = d[B*lba+off:B*lba+off+l]
        rlba = struct.unpack_from('<I', r, 2)[0]
        rsize = struct.unpack_from('<I', r, 10)[0]
        flags = r[25]
        nl = r[32]
        name = r[33:33+nl]
        entries.append((rlba, rsize, flags, name))
        off += l
    return entries

print('root @19:', scan_dir(19))
boot = scan_dir(21)
print('boot @21:', boot)
for e in boot:
    if e[3] == b'GRUB' or e[3] == b'GRUB\x00':
        print('grub dir @', e[0])
        g = scan_dir(e[0])
        for x in g:
            print('  ', x)
# scan all blocks for kernel header (multiboot magic 0x1BADB002 at 0, followed by flags...)
# find 1BADB002
import sys
pos = d.find(bytes.fromhex('02b0ad1b'))
print('multiboot magic found at', pos, 'lba', pos//B if pos>0 else None)
# grub.cfg content
cfgpos = d.find(b'timeout')
print('grub.cfg "timeout" at', cfgpos)
if cfgpos > 0:
    print(d[cfgpos-100:cfgpos+200])
