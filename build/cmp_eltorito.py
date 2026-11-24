import pycdlib, struct, hashlib

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
CATOS = r'K:\Files\CatOS-grub\catos.iso'

# extract SGD eltorito.img
iso = pycdlib.PyCdlib()
iso.open(SGD)
iso.get_file_from_iso(r'K:\Files\CatOS-grub\build\sgd_eltorito.img', rr_path='/boot/grub/i386-pc/eltorito.img')
iso.close()
ei = open(r'K:\Files\CatOS-grub\build\sgd_eltorito.img', 'rb').read()
print('sgd eltorito.img len:', len(ei), 'sha256:', hashlib.sha256(ei).hexdigest()[:16])
print('eltorito first 32B:', ei[:32].hex(' '))

# catos boot image (LBA 55, secs from catalog)
d = open(CATOS, 'rb').read()
cat_lba = struct.unpack('<I', d[17*2048+71:17*2048+75])[0]
cat = d[cat_lba*2048:]
img_lba = struct.unpack('<I', cat[32+8:32+12])[0]
bi_len = min(len(d) - img_lba*2048, 64*2048)
bi = d[img_lba*2048:img_lba*2048+bi_len]
print('catos boot image LBA:', img_lba)
print('catos boot img first 32B:', bi[:32].hex(' '))

# compare: catos boot image bytes vs sgd eltorito.img (first min length)
n = min(len(bi), len(ei))
print('first', n, 'bytes identical:', bi[:n] == ei[:n])
