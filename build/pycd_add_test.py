import pycdlib

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
KERNEL = r'K:\Files\CatOS-grub\build\kernel.bin'

iso = pycdlib.PyCdlib()
iso.open(SGD)
print('rock_ridge mode:', iso.rock_ridge if hasattr(iso, 'rock_ridge') else '?')

tests = [
    ('A', dict(iso_path='/KERNEL.BIN;1', rr_name='kernel.bin')),
    ('B', dict(iso_path='/KERNEL.BIN;1', rr_name='/kernel.bin')),
    ('C', dict(iso_path='/BOOT/KERNEL.BIN;1', rr_name='/boot/kernel.bin')),
]
for tag, kw in tests:
    try:
        iso.add_file(KERNEL, **kw)
        print(tag, 'OK', kw)
    except Exception as e:
        print(tag, 'FAIL', str(e)[:120])
iso.close()
