import pycdlib, struct

ISO = r'K:\Files\CatOS-grub\catos.iso'
d = open(ISO, 'rb').read()
print('size:', len(d), '=', len(d)//2048, 'sectors')

# El Torito
cat_lba = struct.unpack('<I', d[17*2048+71:17*2048+75])[0]
cat = d[cat_lba*2048:]
img_lba = struct.unpack('<I', cat[32+8:32+12])[0]
secs = struct.unpack('<H', cat[32+6:32+8])[0]
print('boot catalog LBA:', cat_lba, 'boot image LBA:', img_lba, 'secs:', secs)

# boot info table inside boot image
bi = d[img_lba*2048:]
bi_pvd, bi_file, bi_length, bi_csum = struct.unpack('<IIII', bi[8:24])
print('boot info table: pvd=%d file=%d length(512sects)=%d csum=%08x' % (bi_pvd, bi_file, bi_length, bi_csum))
print('catalog img LBA matches bi_file?', img_lba == bi_file)

# checksum: sum of 32-bit words of boot image (with csum field zeroed)
import array
words = array.array('I', bi[:bi_length*512])
words[5] = 0  # zero the bi_csum field (offset 20 = word 5)
calc = sum(words) & 0xFFFFFFFF
print('checksum match?', calc == bi_csum, '(calc %08x)' % calc)

# check files via pycdlib
iso = pycdlib.PyCdlib()
iso.open(ISO)
print('== root ==')
for e in iso.list_dir(iso_path='/'):
    n = e.file_identifier().decode('utf-8', 'replace')
    if n in ('.', '..'): continue
    print(' ', n)
print('== /boot/grub ==')
for e in iso.list_dir(iso_path='/boot/grub'):
    n = e.file_identifier().decode('utf-8', 'replace')
    if n in ('.', '..'): continue
    print(' ', n)
# extract grub.cfg
iso.get_file_from_iso(r'K:\Files\CatOS-grub\build\verify_grub.cfg', iso_path='/boot/grub/grub.cfg')
# extract kernel
iso.get_file_from_iso(r'K:\Files\CatOS-grub\build\verify_kernel.bin', iso_path='/kernel.bin')
iso.close()
print('== grub.cfg ==')
print(open(r'K:\Files\CatOS-grub\build\verify_grub.cfg').read())
import os
print('kernel.bin extracted size:', os.path.getsize(r'K:\Files\CatOS-grub\build\verify_kernel.bin'))
