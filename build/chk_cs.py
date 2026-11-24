import struct
s = open(r'K:\Files\CatOS-grub\build\sgd_eltorito.img', 'rb').read()
print('size', len(s))
# El Torito checksum: sum of all bytes as 32-bit little-endian words (16-bit for odd tail?) -> ones-complement?
def cs_le32(data):
    # sum 32-bit LE words, ignore tail <4
    n = len(data) // 4
    tot = 0
    for i in range(n):
        tot = (tot + struct.unpack_from('<I', data, i*4)[0]) & 0xFFFFFFFF
    return (~tot) & 0xFFFFFFFF

def cs_le16(data):
    n = len(data) // 2
    tot = 0
    for i in range(n):
        tot = (tot + struct.unpack_from('<H', data, i*2)[0]) & 0xFFFF
    return ((~tot) & 0xFFFF)

print('target BI_CS = 0x%08X' % struct.unpack_from('<I', s, 20)[0])
print('cs32(no tail) 0x%08X' % cs_le32(s))
print('cs16(no tail) 0x%04X' % cs_le16(s))

# patched variant (BI_FILE -> 21)
s2 = bytearray(s)
struct.pack_into('<I', s2, 12, 21)
print('patched cs32 0x%08X' % cs_le32(bytes(s2)))
# new checksum if we also fix the field
struct.pack_into('<I', s2, 20, cs_le32(bytes(s2)))
print('patched+fix cs32 0x%08X, verify read back 0x%08X' % (cs_le32(bytes(s2)), struct.unpack_from('<I', s2, 20)[0]))
