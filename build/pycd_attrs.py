import pycdlib

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
iso = pycdlib.PyCdlib()
iso.open(SGD)
for e in iso.list_dir(iso_path='/boot/grub/i386-pc'):
    name = e.file_identifier().decode('utf-8', 'replace')
    if not name.startswith('normal') and not name.startswith('multiboot'):
        continue
    print('RR name:', name)
    print('full attrs:', [a for a in dir(e) if not a.startswith('_')])
    for attr in ('extent_location', 'data_length', 'FMT'):
        try:
            print(' ', attr, '=', getattr(e, attr))
        except Exception as ex:
            print(' ', attr, 'ERR', ex)
    # try to find iso name methods
    for m in ('get_iso_name', 'iso_name', 'get_ident', 'name'):
        try:
            v = getattr(e, m)
            print(' ', m, '->', v() if callable(v) else v)
        except Exception:
            pass
iso.close()
