import struct
B = 2048
w = open(r'K:\Files\CatOS-grub\build\catos_work.iso', 'rb').read()
n = open(r'K:\Files\CatOS-grub\catos.iso', 'rb').read()
print('work PVD root rec (156-190):')
r = w[B*16+156:B*16+190]
print(r.hex(' '))
for i in range(0, len(r), 1):
    print('  [%2d] 0x%02X' % (i, r[i]))
print()
print('new ISO PVD root rec (156-190):')
r = n[B*16+156:B*16+190]
print(r.hex(' '))
for i in range(0, len(r), 1):
    print('  [%2d] 0x%02X' % (i, r[i]))
# also compare root dir contents at 19 vs 36
print()
print('work root dir @19 first 40 bytes:', w[B*19:B*19+40].hex(' '))
print('new  root dir @36 first 40 bytes:', n[B*36:B*36+40].hex(' '))
