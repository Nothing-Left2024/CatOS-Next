import struct
B = 2048
d = open(r'K:\Files\CatOS-grub\build\catos_work.iso', 'rb').read()
# kernel size: multiboot magic @1400; find end by next zero / by directory record size
# scan root/boot/grub dirs for KERNEL.BIN
def scan_dir(lba):
    out = []
    off = 0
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
        out.append((rlba, rsize, flags, name))
        off += l
    return out
print('root:', scan_dir(19))
boot = scan_dir(21)
print('boot:', boot)
grub = scan_dir(22)
print('grub:', grub)
# boot image embedded strings - search for search/uuid/prefix in boot image @1398
img = d[B*1398:B*1398+29774]
for kw in [b'search', b'uuid', b'prefix', b'/boot/grub', b'grub.cfg', b'catos', b'CATOS']:
    pos = img.find(kw)
    print('boot img contains %r at %d' % (kw, pos))
# sgd.iso PVD volume id for comparison
s = open(r'K:\Files\CatOS-grub\build\sgd\sgd.iso', 'rb').read()
sp = s[B*16:B*17]
print('sgd.iso PVD vol id: %r app: %r' % (sp[8:40], sp[40:72]))
print('catos_work PVD vol id: %r app: %r' % (d[B*16+8:B*16+40], d[B*16+40:B*16+72]))
