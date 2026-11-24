import struct

PATH = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
d = open(PATH, 'rb').read()

def rd(lba, off, n):
    return d[lba*2048+off:lba*2048+off+n]

# PVD root record at offset 148 (0x94)
rec = d[16*2048+148:16*2048+182]
print('root rec bytes:', rec.hex(' '))
rl = rec[0]
be_lba = struct.unpack('>I', rec[2:6])[0]
le_lba = struct.unpack('<I', rec[6:10])[0]
be_len = struct.unpack('>I', rec[10:14])[0]
le_len = struct.unpack('<I', rec[14:18])[0]
print('rec len=%d  BE_lba=%d LE_lba=%d BE_len=%d LE_len=%d' % (rl, be_lba, le_lba, be_len, le_len))

# choose consistent pair
lba, ln = (be_lba, be_len) if be_lba == le_lba else (le_lba, le_len)
print('using LBA=%d len=%d' % (lba, ln))

def walk(lba, size, path, depth=0, seen=None):
    if seen is None: seen = set()
    if lba in seen: return
    seen.add(lba)
    off = 0
    while off < size and off < 2048*4:
        rec = d[lba*2048+off:]
        rl = rec[0]
        if rl == 0: break
        nl = rec[32]
        name = rec[33:33+nl].decode('latin1')
        flags = rec[25]
        ext = struct.unpack('<I', rec[6:10])[0]   # LE part
        ext_len = struct.unpack('<I', rec[14:18])[0]  # LE part
        isdir = bool(flags & 2)
        if name in ('.', '..'):
            off += rl; continue
        if name.endswith(';1'): name = name[:-2]
        tag = '[D] ' if isdir else '    '
        print('  '*depth + tag + path + name + f'  (LBA {ext}, {ext_len}B)')
        if isdir and depth < 3:
            walk(ext, ext_len, path + name + '/', depth+1, seen)
        off += rl

walk(lba, ln, '/')
