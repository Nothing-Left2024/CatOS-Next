import struct

def boot_info(path, img_lba):
    d = open(path, 'rb').read()
    cat_lba = struct.unpack('<I', d[17*2048+71:17*2048+75])[0]
    cat = d[cat_lba*2048:]
    secs = struct.unpack('<H', cat[32+6:32+8])[0]
    bi = d[img_lba*2048:img_lba*2048+64]
    pvd, bfile, blen, csum = struct.unpack('<IIII', bi[8:24])
    return dict(cat_lba=cat_lba, secs=secs, bi=bi[:32].hex(' '),
                pvd=pvd, bfile=bfile, blen=blen, csum='%08x' % csum)

sgd = boot_info(r'K:\Files\CatOS-grub\build\sgd\sgd.iso', 576)
print('SGD original:')
for k, v in sgd.items():
    print(' ', k, '=', v)

catos = boot_info(r'K:\Files\CatOS-grub\catos.iso', 55)
print('catos (pycdlib written):')
for k, v in catos.items():
    print(' ', k, '=', v)
