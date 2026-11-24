import struct

PATH = r'K:\Files\CatOS-grub\build\sgd\sgd.iso'
d = open(PATH, 'rb').read()
pvd = 16*2048

def rd(lba, off, n):
    return d[lba*2048+off:lba*2048+off+n]

# dump PVD 120..200
print('PVD 120-200:', d[pvd+120:pvd+200].hex(' '))

pt_size = struct.unpack('<I', d[pvd+128:pvd+132])[0]
l_pt = struct.unpack('<I', d[pvd+132:pvd+136])[0]
opt_l_pt = struct.unpack('<I', d[pvd+136:pvd+140])[0]
m_pt = struct.unpack('>I', d[pvd+140:pvd+144])[0]
opt_m_pt = struct.unpack('>I', d[pvd+144:pvd+148])[0]
print('path table size:', pt_size, 'L_pt@', l_pt, 'optL:', opt_l_pt, 'M_pt@', m_pt, 'optM:', opt_m_pt)

# read L path table first entry -> root extent
lpt = d[l_pt*2048:]
print('LPT first 16 bytes:', lpt[:16].hex(' '))
len_di = lpt[0]
ext_attr = lpt[1]
root_extent = struct.unpack('<I', lpt[2:6])[0]
parent = struct.unpack('<H', lpt[6:8])[0]
name = lpt[8:8+len_di]
print('root entry: len_di=%d extent=%d parent=%d name=%r' % (len_di, root_extent, parent, name))

# read M path table (BE) first entry
mpt = d[m_pt*2048:]
root_extent_m = struct.unpack('>I', mpt[2:6])[0]
print('M path table root extent:', root_extent_m)

root_lba = root_extent
# find root dir size: walk first record
seg = d[root_lba*2048:root_lba*2048+2048]
print('root dir first rec:', seg[:40].hex(' '))
root_size = struct.unpack('<I', seg[10:14])[0]
print('root dir size (LE rec[10:14]):', root_size)
