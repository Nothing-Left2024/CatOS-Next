data = open(r'F:\qemu-w64-setup-20240812.exe','rb').read()
print('size', len(data))
for sig in [b'Nullsoft', b'Inno Setup', b'InstallShield', b'NSIS', b'nsis', b'7-Zip', b'MZ']:
    i = data.find(sig)
    print(sig, 'at', i)
# PE headers
import struct
print('e_lfanew', struct.unpack('<I', data[0x3c:0x40])[0])
