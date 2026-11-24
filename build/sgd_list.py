import pycdlib

PATH = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
iso = pycdlib.PyCdlib()
iso.open(PATH)

def walk(path, depth=0):
    try:
        entries = iso.list_dir(iso_path=path)
    except Exception as e:
        print('  '*depth + f'<fail {path}: {e}>')
        return
    for d in entries:
        name = d.file_identifier().decode('utf-8', 'replace')
        if name in ('.', '..'):
            continue
        isdir = d.is_dir()
        size = ''
        try:
            size = d.file_data_length
        except Exception:
            pass
        print('  '*depth + ('[D] ' if isdir else '    ') + path.rstrip('/') + '/' + name + (f'  ({size}B)' if size else ''))
        if isdir and depth < 4:
            walk(path.rstrip('/') + '/' + name, depth+1)

walk('/')
iso.close()
