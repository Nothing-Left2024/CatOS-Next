import pycdlib, struct

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
d = open(SGD, 'rb').read()

# root listing
iso = pycdlib.PyCdlib()
iso.open(SGD)
print('== SGD root ==')
for e in iso.list_dir(iso_path='/'):
    n = e.file_identifier().decode('utf-8', 'replace')
    if n in ('.', '..'): continue
    print(' ', n)
print('== SGD /boot ==')
for e in iso.list_dir(iso_path='/boot'):
    n = e.file_identifier().decode('utf-8', 'replace')
    if n in ('.', '..'): continue
    print(' ', n)
iso.close()

# boot image at LBA 576: first 128 bytes hex + look for magic strings
img = d[576*2048:576*2048+2048]
print('== boot image (LBA 576) first 64B ==')
print(img[:64].hex(' '))
for pat in (b'GRUB', b'isolinux', b'SYSLINUX', b'EL TORITO', b'\xfa\x80'):
    print(pat, 'found at', img.find(pat))

# eltorito.img in i386-pc?
print('== search eltorito/cdboot in i386-pc names ==')
iso = pycdlib.PyCdlib()
iso.open(SGD)
for e in iso.list_dir(iso_path='/boot/grub/i386-pc'):
    n = e.file_identifier().decode('utf-8', 'replace')
    if 'eltorito' in n.lower() or 'cdboot' in n.lower() or 'boot' in n.lower():
        print(' ', n, 'len=', e.data_length)
iso.close()
