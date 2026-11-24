import pycdlib, os, sys

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
OUT = r'K:\Files\CatOS-grub\build\catos_isofiles'
os.makedirs(OUT, exist_ok=True)

iso = pycdlib.PyCdlib()
iso.open(SGD)

def extract(iso_path, rr_name, dest_rel):
    dest = os.path.join(OUT, dest_rel)
    os.makedirs(os.path.dirname(dest), exist_ok=True)
    try:
        iso.get_file_from_iso(dest, iso_path=iso_path)
        return True
    except Exception as e:
        print('FAIL', iso_path, rr_name, e)
        return False

count = 0
# /boot/grub/i386-pc/*  (all files)
for d in iso.list_dir(iso_path='/BOOT/GRUB/I386-PC'):
    name8 = d.file_identifier().decode('utf-8', 'replace')
    if name8 in ('.', '..'):
        continue
    rr = None
    try:
        rr = d.rock_ridge_get_name()
    except Exception:
        rr = None
    if rr is None:
        rr = name8
    dest = os.path.join('i386-pc', rr)
    if extract('/BOOT/GRUB/I386-PC/' + name8, rr, dest):
        count += 1
print('extracted i386-pc files:', count)

for d in iso.list_dir(iso_path='/BOOT/GRUB'):
    name8 = d.file_identifier().decode('utf-8', 'replace')
    if name8 in ('.', '..'):
        continue
    rr = None
    try:
        rr = d.rock_ridge_get_name()
    except Exception:
        rr = name8
    if rr is None:
        rr = name8
    if rr.lower().endswith('.cfg') or rr.lower().endswith('.pf2') or rr.lower().endswith('.lst'):
        extract('/BOOT/GRUB/' + name8, rr, os.path.join('grub', rr))

for d in iso.list_dir(iso_path='/BOOT/GRUB/FONTS'):
    name8 = d.file_identifier().decode('utf-8', 'replace')
    if name8 in ('.', '..'):
        continue
    rr = None
    try:
        rr = d.rock_ridge_get_name()
    except Exception:
        rr = name8
    if rr is None:
        rr = name8
    extract('/BOOT/GRUB/FONTS/' + name8, rr, os.path.join('grub', 'fonts', rr))

iso.close()
print('done. OUT=', OUT)
