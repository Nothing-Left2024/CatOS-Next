import struct
B = 2048

def pvd_fields(path, label):
    d = open(path, 'rb').read()
    p = d[B*16:B*17]
    print('==== %s ====' % label)
    print('type=%d id=%s ver=%d' % (p[0], p[1:6], p[6]))
    print('vol_space=<%d>be<%d>' % (struct.unpack_from('<I', p, 80)[0], struct.unpack_from('>I', p, 84)[0]))
    print('block_size=<%d>be<%d>' % (struct.unpack_from('<H', p, 128)[0], struct.unpack_from('>H', p, 130)[0]))
    print('pt_size=<%d>be<%d>' % (struct.unpack_from('<I', p, 132)[0], struct.unpack_from('>I', p, 136)[0]))
    print('lpt=<%d>be<%d> mpt=<%d>be<%d>' % (
        struct.unpack_from('<I', p, 140)[0], struct.unpack_from('>I', p, 144)[0],
        struct.unpack_from('<I', p, 148)[0], struct.unpack_from('>I', p, 152)[0]))
    r = p[156:190]
    print('root rec len=%d lba=<%d> size=<%d> flags=%d nl=%d name=%r' % (
        r[0], struct.unpack_from('<I', r, 2)[0], struct.unpack_from('<I', r, 10)[0], r[25], r[32], r[33:33+r[32]]))
    # supplementary volume descriptor?
    svd = d[B*17:B*18]
    print('block17: type=%d id=%s' % (svd[0], svd[1:6]))

pvd_fields(r'K:\Files\CatOS-grub\build\catos_work.iso', 'catos_work.iso')
pvd_fields(r'K:\Files\CatOS-grub\catos.iso', 'catos.iso (new)')
