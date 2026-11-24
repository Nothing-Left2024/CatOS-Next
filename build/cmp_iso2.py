import struct
B = 2048

def read_iso(p):
    d = open(p, 'rb').read()
    return d

def dump_iso(p, label):
    d = read_iso(p)
    print('==== %s (%d bytes = %d blocks) ====' % (label, len(d), len(d) // B))
    # PVD at 16
    pvd = d[B*16:B*17]
    print('PVD type=%d id=%s vol=%s' % (pvd[0], pvd[1:6], pvd[8:40].rstrip(b' ')))
    vs = struct.unpack_from('<I', pvd, 80)[0]
    print('volume sectors (LE) = %d' % vs)
    root_rec = pvd[156:190]
    rlba = struct.unpack_from('<I', root_rec, 2)[0]
    rsize = struct.unpack_from('<I', root_rec, 10)[0]
    print('PVD root dir: lba=%d size=%d' % (rlba, rsize))
    pt_size = struct.unpack_from('<I', pvd, 132)[0]
    lpt = struct.unpack_from('<I', pvd, 140)[0]
    mpt = struct.unpack_from('<I', pvd, 148)[0]
    print('path tables: size=%d lpt=%d mpt=%d' % (pt_size, lpt, mpt))
    # boot record at 17
    br = d[B*17:B*18]
    print('boot rec: type=%d id=%s system=%s' % (br[0], br[1:6], br[7:39].rstrip(b' ')))
    cat = struct.unpack_from('<I', br, 71)[0]
    print('boot catalog lba = %d' % cat)
    # catalog
    c = d[B*cat:B*cat+64]
    print('catalog[0:8]=%s load_rba(u32@8)=%d sectors(u16@6)=%d' % (
        c[0:8].hex(' '), struct.unpack_from('<I', c, 8)[0], struct.unpack_from('<H', c, 6)[0]))
    # boot image location: find BI_FILE in catalog entry? Use boot img lba from catalog
    img_lba = struct.unpack_from('<I', c, 8)[0]
    img = d[B*img_lba:B*img_lba+40]
    print('boot image @%d first 24 bytes: %s' % (img_lba, img[:24].hex(' ')))
    print('  +8 pvd=%d +12 file=%d +16 len=%d +20 cs=0x%08X' % (
        struct.unpack_from('<I', img, 8)[0],
        struct.unpack_from('<I', img, 12)[0],
        struct.unpack_from('<I', img, 16)[0],
        struct.unpack_from('<I', img, 20)[0]))
    # root dir contents
    rd = d[B*rlba:B*rlba+B]
    print('root dir first 3 records:')
    off = 0
    for i in range(3):
        l = rd[off]
        if l == 0:
            print('  (end/zero)')
            break
        name = rd[off+33:off+33+rd[off+32]]
        frlba = struct.unpack_from('<I', rd, off+2)[0]
        print('  len=%d name=%r lba=%d' % (l, name, frlba))
        off += l
    return d

a = dump_iso(r'K:\Files\CatOS-grub\build\catos_work.iso', 'catos_work.iso')
print()
b = dump_iso(r'K:\Files\CatOS-grub\catos.iso', 'catos.iso')
