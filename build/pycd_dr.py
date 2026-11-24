import pycdlib

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
iso = pycdlib.PyCdlib()
iso.open(SGD)
for d in iso.list_dir(iso_path='/BOOT/GRUB/I386-PC'):
    print('attrs:', [a for a in dir(d) if not a.startswith('_')])
    print('ident:', d.file_identifier())
    break
iso.close()
