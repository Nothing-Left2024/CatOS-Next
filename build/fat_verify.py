# fat_verify.py - offline verifier for the FAT32 volume CatOS writes.
# Usage: fat_verify.py <raw-image>
import sys, struct

data = open(sys.argv[1], 'rb').read()

def rd(off, n):
    return data[off:off+n]

mbr = rd(0, 512)
assert mbr[510:512] == b'\x55\xAA', 'no MBR signature'
part = None
for i in range(4):
    e = mbr[446 + i*16: 446 + (i+1)*16]
    if e[4] in (0x0B, 0x0C):
        part = struct.unpack('<I', e[8:12])[0]
if part is None:
    sys.exit('no FAT32 partition')

dbr = rd(part * 512, 512)
bps = struct.unpack('<H', dbr[0x0B:0x0D])[0]
spc = dbr[0x0D]
rsvd = struct.unpack('<H', dbr[0x0E:0x10])[0]
nfats = dbr[0x10]
fatsz = struct.unpack('<I', dbr[0x24:0x28])[0]
root = struct.unpack('<I', dbr[0x2C:0x30])[0]
print('BPB: bps=%d spc=%d rsvd=%d nfats=%d fatsz=%d root=%d' % (bps, spc, rsvd, nfats, fatsz, root))

fat_off = (part + rsvd) * 512
data_off = (part + rsvd + nfats * fatsz) * 512
csz = spc * bps
maxclus = fatsz * bps // 4

def fat(c):
    if c < 2 or c >= maxclus:
        return 0x0FFFFFFF
    return struct.unpack('<I', rd(fat_off + c*4, 4))[0] & 0x0FFFFFFF

def cluster(c):
    return rd(data_off + (c-2)*csz, csz)

def chain(c):
    out = []
    while 2 <= c < maxclus and len(out) < 100000:
        out.append(c)
        n = fat(c)
        if n >= 0x0FFFFFF8:
            break
        c = n
    return out

def cksum(n83):
    s = 0
    for b in n83:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s

def read_dir(clus):
    entries = []
    lfn = {}
    for c in chain(clus):
        buf = cluster(c)
        for i in range(0, len(buf), 32):
            e = buf[i:i+32]
            if e[0] == 0x00:
                return entries, lfn
            if e[0] == 0xE5:
                lfn = {}
                continue
            attr = e[11]
            if attr == 0x0F:
                seq = e[0] & 0x1F
                chars = e[1:11] + e[14:26] + e[28:32]
                lfn[seq] = (chars, e[13])
                continue
            if attr & 0x08:
                lfn = {}
                continue
            name83 = e[0:11]
            longname = None
            if lfn:
                parts = []
                for s in sorted(lfn):
                    raw = lfn[s][0]
                    part = ''
                    for k in range(0, len(raw), 2):
                        ch = raw[k] | (raw[k+1] << 8)
                        if ch == 0:
                            break
                        if ch == 0xFFFF:
                            continue
                        part += chr(ch) if ch < 128 else '?'
                    parts.append(part)
                cand = ''.join(parts)
                sum_ok = all(v[1] == cksum(name83) for v in lfn.values())
                longname = (cand, sum_ok, len(lfn))
            clus_first = (struct.unpack('<H', e[20:22])[0] << 16) | struct.unpack('<H', e[26:28])[0]
            size = struct.unpack('<I', e[28:32])[0]
            entries.append(dict(name83=name83, attr=attr, clus=clus_first, size=size, lfn=longname))
            lfn = {}
    return entries, lfn

def n83str(n):
    b = n[:8].decode('latin1').rstrip()
    e = n[8:11].decode('latin1').rstrip()
    return b + ('.' + e if e else '')

def show(entries, indent=''):
    for e in entries:
        n = n83str(e['name83'])
        kind = 'DIR ' if e['attr'] & 0x10 else 'FILE'
        extra = ''
        if e['lfn']:
            name, ok, nent = e['lfn']
            extra = '  LFN="%s" entries=%d checksum=%s' % (name, nent, 'OK' if ok else 'BAD')
        print('%s%s %-11s size=%-6d clus=%-5d%s' % (indent, kind, n, e['size'], e['clus'], extra))

print('\n== root ==')
root_entries, _ = read_dir(root)
show(root_entries)

docs = None
for e in root_entries:
    if n83str(e['name83']) == 'DOCS':
        docs = e
print('\n== /DOCS ==')
docs_entries, _ = (read_dir(docs['clus']) if docs else ([], None))
show(docs_entries)

def content(e):
    buf = b''.join(cluster(c) for c in chain(e['clus']))
    return buf[:e['size']]

for label, ents in (('/BIGFILE.DAT', root_entries), ('/DOCS/BIGFILE.DAT', docs_entries)):
    for e in ents:
        if n83str(e['name83']) == 'BIGFILE.DAT':
            c = content(e)
            pat = bytes((i & 0xFF) for i in range(len(c)))
            print('\n%s: %d bytes, pattern match=%s, clusters=%d'
                  % (label, len(c), c == pat, len(chain(e['clus']))))

used = sum(1 for c in range(2, maxclus) if fat(c) != 0)
free = maxclus - 2 - used
print('\nFAT: maxclus=%d used=%d free=%d' % (maxclus, used, free))

deleted = 0
for c in (chain(docs['clus']) if docs else []):
    buf = cluster(c)
    for i in range(0, len(buf), 32):
        if buf[i] == 0xE5:
            deleted += 1
print('deleted slots still present in /DOCS: %d' % deleted)
