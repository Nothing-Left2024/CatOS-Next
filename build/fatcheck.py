import struct
D = open(r'K:\Files\CatOS-grub\disk.img', 'rb')
S = 512

def rd(lba, n=1):
    D.seek(lba*S); return D.read(n*S)

# MBR
mbr = rd(0)
print('MBR 55AA:', hex(mbr[510]), hex(mbr[511]))
for i in range(4):
    e = mbr[446+i*16:446+i*16+16]
    if e[4] in (0x0B, 0x0C):
        start = struct.unpack('<I', e[8:12])[0]
        nsect = struct.unpack('<I', e[12:16])[0]
        print(f'part{i}: type={e[4]:02x} start={start} sectors={nsect}')

dbr = rd(start)
print('DBR 55AA:', hex(dbr[510]), hex(dbr[511]))
bps = struct.unpack('<H', dbr[0x0B:0x0D])[0]
spc = dbr[0x0D]
rsvd = struct.unpack('<H', dbr[0x0E:0x10])[0]
nfat = dbr[0x10]
fatsz = struct.unpack('<I', dbr[0x24:0x28])[0]
rootc = struct.unpack('<I', dbr[0x2C:0x30])[0]
data_start = start + rsvd + nfat*fatsz
print(f'bps={bps} spc={spc} rsvd={rsvd} nfat={nfat} fatsz={fatsz} root={rootc} data_start={data_start}')

def clus_lba(c): return data_start + (c-2)*spc

# FAT
fat1 = rd(start+rsvd, fatsz)
def fat_get(c):
    return struct.unpack('<I', fat1[c*4:c*4+4])[0] & 0x0FFFFFFF

def show_dir(c, indent=''):
    seen = set()
    while c >= 2 and c not in seen and fat_get(c) != 0x0FFFFFFF:
        seen.add(c)
        buf = rd(clus_lba(c), spc)
        for i in range(0, len(buf), 32):
            en = buf[i:i+32]
            nm = en[:11]
            if nm[0] == 0x00: return
            if nm[0] == 0xE5: continue
            attr = en[11]
            if attr == 0x0F or (attr & 0x08): continue
            cl = struct.unpack('<H', en[26:28])[0] | (struct.unpack('<H', en[20:22])[0] << 16)
            sz = struct.unpack('<I', en[28:32])[0]
            name = nm[:8].decode('ascii', 'replace').rstrip(' ')
            ext = nm[8:11].decode('ascii', 'replace').rstrip(' ')
            full = name + ('.' + ext if ext else '')
            print(f'{indent}{full}  attr={attr:02x} clus={cl} size={sz}')
        c = fat_get(c)
    print(f'{indent}(chain end c={c})')

print('\n== root dir (cluster %d) ==' % rootc)
show_dir(rootc)

print('\n== etc dir (cluster 4) ==')
show_dir(4)

print('\n== FAT clusters 0..20 ==')
for c in range(0, 21):
    print(f'  clus {c}: {fat_get(c):#010x}')

print('\n== raw cluster 3 (dev) first 64 bytes ==')
b3 = rd(clus_lba(3), 8)[:64]
print(b3.hex(' '))
print('\n== raw cluster 4 (etc) first 64 bytes ==')
b4 = rd(clus_lba(4), 8)[:64]
print(b4.hex(' '))
print('\n== raw cluster 17 (should be motd) first 64 bytes ==')
b17 = rd(clus_lba(17), 8)[:64]
print(b17.hex(' '))
