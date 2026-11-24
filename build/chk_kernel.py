b = open(r'K:\Files\CatOS-grub\build\kernel.bin', 'rb').read()
print('size:', len(b))
print('first 32B:', b[:32].hex(' '))
print('magic at:', b.find(bytes.fromhex('02b0ad1b')))
# if header present, dump fields
m = b.find(bytes.fromhex('02b0ad1b'))
if m >= 0:
    import struct
    magic, flags, csum = struct.unpack_from('<III', b, m)
    print('header@%d: magic=%08x flags=%08x checksum=%08x' % (m, magic, flags, csum))
