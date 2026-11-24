import struct

def rd(d, lba, off, n):
    return d[lba*2048+off:lba*2048+off+n]

d = open('shellos.iso','rb').read()
print('shellos.iso size:', len(d), '=', len(d)//2048, 'sectors')
pvd = 16*2048
print('PVD:', d[pvd:pvd+6], 'vol size:', struct.unpack('<I', rd(d,16,80,4))[0])
print('Boot Record LBA17 type:', hex(d[17*2048]), 'platform:', d[17*2048+7])
cat_lba = struct.unpack('<I', rd(d,17,71,4))[0]
print('boot catalog LBA:', cat_lba)
cat = d[cat_lba*2048:]
print('catalog sig:', cat[:2].hex(), 'entry1 id:', hex(cat[32]), 'media:', hex(cat[32+1]), 'load seg:', hex(struct.unpack('<H', cat[32+2:32+4])[0]), 'secs:', hex(struct.unpack('<H', cat[32+6:32+8])[0]), 'img LBA:', hex(struct.unpack('<I', cat[32+8:32+12])[0]))

def walk(d, lba, size, path, depth=0):
    off = 0
    while off < size:
        rec = d[lba*2048+off:]
        reclen = rec[0]
        if reclen == 0:
            break
        name_len = rec[32]
        name = rec[33:33+name_len].decode('latin1')
        flags = rec[25]
        ext = struct.unpack('<I', rec[6:10])[0]
        ext_len = struct.unpack('<I', rec[10:14])[0]
        isdir = bool(flags & 2)
        if name in ('.', '..'):
            off += reclen
            continue
        if name.endswith(';1'):
            name = name[:-2]
        print('  '*depth + ('[D] ' if isdir else '    ') + path + name + f'  (LBA {ext}, {ext_len}B)')
        if isdir and depth < 3:
            walk(d, ext, ext_len, path + name + '/', depth+1)
        off += reclen

root_lba = struct.unpack('<I', rd(d,16,162,4))[0]
root_len = struct.unpack('<I', rd(d,16,166,4))[0]
print('root dir LBA:', root_lba, 'len:', root_len)
walk(d, root_lba, root_len, '/')
