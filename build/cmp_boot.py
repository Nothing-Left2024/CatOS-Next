import struct
d = open('catos.iso', 'rb').read()
B = 2048
boot = d[B*21:B*21+512]
print('ISO boot image @21, first 40 bytes:')
print(boot[:40].hex(' '))
print('offset 4-23 as u32 LE:')
for off in range(4, 24, 4):
    print('  +%02d: 0x%08X' % (off, struct.unpack_from('<I', boot, off)[0]))
print('raw sgd_eltorito.img:')
s = open('build/sgd_eltorito.img', 'rb').read()
print(s[:40].hex(' '))
for off in range(4, 24, 4):
    print('  +%02d: 0x%08X' % (off, struct.unpack_from('<I', s, off)[0]))
