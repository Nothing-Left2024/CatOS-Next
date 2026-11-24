import pycdlib

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
KERNEL = r'K:\Files\CatOS-grub\build\kernel.bin'

iso = pycdlib.PyCdlib()
iso.open(SGD)

tests = [
    ('1', dict(iso_path='/BOOT/KERNEL.BIN;1', rr_name='kernel.bin')),
    ('2', dict(iso_path='/boot/kernel.bin;1', rr_name='kernel.bin')),
    ('3', dict(iso_path='/BOOT/KERNEL.BIN', rr_name='kernel.bin')),
    ('4', dict(iso_path='/BOOT/KERNEL.BIN;1', rr_name='KERNEL.BIN;1')),
]
for tag, kw in tests:
    try:
        iso.add_file(KERNEL, **kw)
        print(tag, 'OK')
    except Exception as e:
        print(tag, 'FAIL:', str(e)[:150])

# probe parent dir lookup: what's the iso9660 name of /BOOT?
try:
    rec = iso._find_iso_record('/BOOT')
    print('iso record /BOOT found, ident:', rec.file_identifier())
except Exception as e:
    print('iso /BOOT not found:', str(e)[:120])
try:
    rec = iso._find_rr_record('/boot')
    print('rr record /boot found, ident:', rec.file_identifier())
except Exception as e:
    print('rr /boot not found:', str(e)[:120])
iso.close()
