#!/usr/bin/env python3
"""fatdump.py - parse the CatOS FAT32 volume out of a raw disk image and
print every directory entry with its long-name entries (sequence, stored
checksum vs. recomputed checksum).  Used to diagnose LFN problems that the
guest only shows as a wrong/odd file name.

    python build/fatdump.py build/disk_raw.img [PATH]
"""
import struct
import sys

img = sys.argv[1] if len(sys.argv) > 1 else 'build/disk_raw.img'
want = (sys.argv[2] if len(sys.argv) > 2 else '/').upper()
f = open(img, 'rb')

mbr = f.read(512)
lba = 0
for i in range(4):
    e = mbr[0x1BE + i * 16:0x1BE + (i + 1) * 16]
    if e[0] not in (0x00, 0x80):
        continue
    if e[4] in (0x0B, 0x0C, 0x06, 0x0E):
        lba = struct.unpack('<I', e[8:12])[0]
        break

base = lba * 512
f.seek(base)
bpb = f.read(512)
bps = struct.unpack('<H', bpb[11:13])[0]
spc = bpb[13]
rsv = struct.unpack('<H', bpb[14:16])[0]
nfat = bpb[16]
fatsz = struct.unpack('<I', bpb[36:40])[0]
root = struct.unpack('<I', bpb[44:48])[0]
print('partition lba %d  bps %d spc %d rsv %d nfat %d fatsz %d root %d'
      % (lba, bps, spc, rsv, nfat, fatsz, root))

data0 = base + (rsv + nfat * fatsz) * bps
clus = bps * spc
f.seek(base + rsv * bps)
fat = f.read(fatsz * bps)


def nxt(c):
    return struct.unpack('<I', fat[c * 4:c * 4 + 4])[0] & 0x0FFFFFFF


def rc(c):
    f.seek(data0 + (c - 2) * clus)
    return f.read(clus)


def chk(n83):
    s = 0
    for b in n83:
        s = (((s & 1) << 7) + (s >> 1) + b) & 0xFF
    return s


def scan(c):
    ents = []
    while 2 <= c < 0x0FFFFFF8:
        buf = rc(c)
        lfn = []
        for i in range(clus // 32):
            en = buf[i * 32:(i + 1) * 32]
            if len(en) < 32:
                return ents
            if en[0] == 0x00:
                return ents
            if en[0] == 0xE5:
                lfn = []
                continue
            if en[11] == 0x0F:
                lfn.append(en)
                continue
            if en[11] & 0x08:
                lfn = []
                continue
            ents.append((bytes(en[0:11]), en[11], lfn[:], en))
            lfn = []
        c = nxt(c)
    return ents


def lfn_text(lfn):
    out = []
    for e in lfn:
        chars = b''.join(e[o:o + 2] for o in (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30))
        vals = [int.from_bytes(chars[i:i + 2], 'little') for i in range(0, 26, 2)]
        t = ''
        for v in vals:
            if v == 0:
                break
            t += chr(v) if 0x20 <= v < 0x7F else '\\u%04x' % v
        out.append((e[0], e[13], t))
    return out


def find_dir(path):
    c = root
    if path in ('/', ''):
        return c
    for part in [p for p in path.split('/') if p]:
        hit = None
        for n83, attr, lfn, en in scan(c):
            disp = None
            names = lfn_text(lfn)
            if names:
                disp = ''.join(t for _, _, t in reversed(names))
            else:
                d = n83.rstrip(b' ').decode('latin1')
                if d:
                    base_name = n83[:8].rstrip(b' ').decode('latin1')
                    ext = n83[8:11].rstrip(b' ').decode('latin1')
                    disp = base_name + ('.' + ext if ext else '')
            if disp and disp.upper() == part:
                hit = (struct.unpack('<H', en[20:22])[0] << 16) | struct.unpack('<H', en[26:28])[0]
                break
        if hit is None:
            return None
        c = hit
    return c


c = find_dir(want)
if c is None:
    print('path not found:', want)
    raise SystemExit(1)

ents = scan(c)
print('%s: %d entries (cluster %d)' % (want, len(ents), c))
bad = 0
for n83, attr, lfn, en in ents:
    disp83 = ''.join(chr(x) if 0x20 <= x < 0x7F else '.%02x' % x for x in n83)
    names = lfn_text(lfn)
    line = '  %-12s attr%02x lfn%d' % (disp83, attr, len(lfn))
    if names:
        joined = ''.join(t for _, _, t in reversed(names))
        sums = {s for _, s, _ in names}
        calc = chk(n83)
        ok = sums == {calc}
        if not ok:
            bad += 1
        line += '  "%s"  seq=%s sum=%s calc=%02x %s' % (
            joined, ','.join('%02x' % s for s, _, _ in names),
            ','.join('%02x' % s for _, s, _ in names), calc,
            'OK' if ok else '**CHECKSUM MISMATCH**')
    print(line)

if bad:
    print('\n%d entries with a bad LFN checksum' % bad)
