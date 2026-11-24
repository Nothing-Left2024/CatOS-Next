import pycdlib, hashlib, os

ISO = r'K:\Files\CatOS-grub\catos.iso'
SRC = r'K:\Files\CatOS-grub\build\kernel.bin'
CFG_SRC = r'K:\Files\CatOS-grub\build\grub_catos.cfg'

iso = pycdlib.PyCdlib()
iso.open(ISO)
iso.get_file_from_iso(r'K:\Files\CatOS-grub\build\iso_kernel.bin', rr_path='/kernel.bin')
iso.get_file_from_iso(r'K:\Files\CatOS-grub\build\iso_grub.cfg', rr_path='/boot/grub/grub.cfg')
iso.close()

a = open(SRC, 'rb').read()
b = open(r'K:\Files\CatOS-grub\build\iso_kernel.bin', 'rb').read()
print('src kernel:', len(a), hashlib.sha256(a).hexdigest()[:16])
print('iso kernel:', len(b), hashlib.sha256(b).hexdigest()[:16])
print('kernel identical:', a == b)

c = open(CFG_SRC, 'rb').read()
d = open(r'K:\Files\CatOS-grub\build\iso_grub.cfg', 'rb').read()
print('iso grub.cfg (%d B):' % len(d))
print(d.decode('ascii'))
