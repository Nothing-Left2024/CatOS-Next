import pycdlib

SGD = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
iso = pycdlib.PyCdlib()
iso.open(SGD)

def try_list(p):
    try:
        ents = iso.list_dir(iso_path=p)
        return [e for e in ents if e.file_identifier().decode('utf-8','replace') not in ('.','..')]
    except Exception as e:
        return 'ERR: ' + str(e)[:120]

print('/boot/grub/i386-pc ->', len(try_list('/boot/grub/i386-pc') or '') if not isinstance(try_list('/boot/grub/i386-pc'), str) else try_list('/boot/grub/i386-pc'))

ents = try_list('/boot/grub/i386-pc')
if not isinstance(ents, str):
    for e in ents[:5]:
        print('  name:', e.file_identifier().decode('utf-8','replace'))
        attrs = [a for a in dir(e) if not a.startswith('_')]
        print('  attrs:', attrs[:20])

# try extracting one file with rr_name
import os
dest = r'K:\Files\CatOS-grub\build\extract_test.mod'
try:
    iso.get_file_from_iso(dest, rr_name='/boot/grub/i386-pc/normal.mod')
    print('extract via rr_name OK:', os.path.getsize(dest))
except Exception as e:
    print('extract via rr_name FAIL:', str(e)[:200])
iso.close()
