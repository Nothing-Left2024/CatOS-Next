#!/usr/bin/env python3
"""inject_grub.py - make a CatOS-formatted raw disk directly bootable.

Takes a raw disk formatted by CatOS `format` (FAT32 partition at LBA 2048)
and installs GRUB for i386-pc BIOS:
  * boot.img  -> LBA 0 boot code (partition table preserved)
  * core.img  -> LBA 1..N (the 1 MiB gap before the partition)
  * /boot/kernel.bin + /boot/grub/grub.cfg -> written into the FAT32 volume

Usage:
  python build/inject_grub.py <disk.img> <kernel.bin> <grub_root>

grub_root is the extracted grub-2.06-for-windows directory.
"""
import os
import struct
import sys

BPS = 512

def read_bpb(disk_bytes, part_lba):
    b = disk_bytes[part_lba * BPS:part_lba * BPS + BPS]
    return dict(
        spc=b[13],
        rsvd=struct.unpack_from('<H', b, 14)[0],
        nfats=b[16],
        fatsz=struct.unpack_from('<I', b, 36)[0],
        root=struct.unpack_from('<I', b, 44)[0],
        tot=struct.unpack_from('<I', b, 32)[0],
    )

class Fat:
    def __init__(self, path, part_lba):
        self.path = path
        self.p = part_lba
        self.d = bytearray(open(path, 'rb').read())
        bp = read_bpb(bytes(self.d), part_lba)
        self.spc = bp['spc']; self.rsvd = bp['rsvd']
        self.nfats = bp['nfats']; self.fatsz = bp['fatsz']; self.root = bp['root']
        self.data0 = part_lba + bp['rsvd'] + bp['nfats'] * bp['fatsz']
        self.fat0 = part_lba + bp['rsvd']
        self.nclus = (bp['tot'] - bp['rsvd'] - bp['nfats'] * bp['fatsz']) // bp['spc']

    def clus_lba(self, c):
        return self.data0 + (c - 2) * self.spc

    def fat_entry(self, c):
        off = self.fat0 * BPS + c * 4
        return struct.unpack_from('<I', self.d, off)[0] & 0x0FFFFFFF

    def set_fat(self, c, val):
        for f in range(self.nfats):
            off = (self.fat0 + f * self.fatsz) * BPS + c * 4
            cur = struct.unpack_from('<I', self.d, off)[0]
            struct.pack_into('<I', self.d, off, (cur & 0xF0000000) | (val & 0x0FFFFFFF))

    def alloc(self, n):
        """Allocate n consecutive free clusters; return first cluster."""
        need = 0; start = -1
        for c in range(2, self.nclus + 2):
            if self.fat_entry(c) == 0:
                if start < 0: start = c
                need += 1
                if need == n:
                    for k in range(start, start + n):
                        self.set_fat(k, 0x0FFFFFFF if k == start + n - 1 else k + 1)
                    return start
            else:
                start = -1; need = 0
        raise RuntimeError('no contiguous space for %d clusters' % n)

    def dir_slots(self, clus):
        """Return list of (lba, offset) for every 32-byte slot in a dir chain."""
        slots = []; c = clus; seen = set()
        while 2 <= c <= self.nclus + 1 and c not in seen:
            seen.add(c)
            lba = self.clus_lba(c)
            for i in range(self.spc * BPS // 32):
                slots.append((lba, i * 32))
            nxt = self.fat_entry(c)
            if nxt >= 0x0FFFFFF8 or nxt < 2: break
            c = nxt
        return slots

    def grow_dir(self, clus):
        """Append one cluster to a directory chain (root never full again)."""
        c = clus
        while True:
            nxt = self.fat_entry(c)
            if nxt >= 0x0FFFFFF8 or nxt < 2: break
            c = nxt
        newc = self.alloc(1)
        self.set_fat(c, newc)
        self.set_fat(newc, 0x0FFFFFFF)
        lba = self.clus_lba(newc)
        self.d[lba * BPS:lba * BPS + self.spc * BPS] = b'\0' * (self.spc * BPS)
        return newc

    def find_slot(self, parent_clus):
        for lba, off in self.dir_slots(parent_clus):
            if self.d[lba * BPS + off] in (0, 0xE5):
                return lba * BPS + off
        newc = self.grow_dir(parent_clus)
        return self.clus_lba(newc) * BPS

    def write_file(self, parent_clus, name, data):
        """Write a file into a directory (simple: append, no long names)."""
        nclus = max(1, (len(data) + self.spc * BPS - 1) // (self.spc * BPS))
        first = self.alloc(nclus)
        for k in range(nclus):
            lba = self.clus_lba(first + k)
            chunk = data[k * self.spc * BPS:(k + 1) * self.spc * BPS]
            chunk = chunk + b'\0' * (self.spc * BPS - len(chunk))
            self.d[lba * BPS:lba * BPS + len(chunk)] = chunk
        # find a free slot in the parent directory (grow it if full)
        off = self.find_slot(parent_clus)
        nm, ext = name.split('.') if '.' in name else (name, '')
        ent = bytearray(32)
        e = (nm[:8].upper()).ljust(8)
        x = ext[:3].upper().ljust(3)
        ent[0:11] = (e + x).encode()
        ent[11] = 0x20
        struct.pack_into('<H', ent, 20, first >> 16)
        struct.pack_into('<H', ent, 26, first & 0xFFFF)
        struct.pack_into('<I', ent, 28, len(data))
        self.d[off:off + 32] = ent
        return first

    def mkdir(self, parent_clus, name):
        nclus = 1
        first = self.alloc(nclus)
        lba = self.clus_lba(first)
        # "." and ".." entries
        for idx, (nm, cl) in enumerate([('.', first), ('..', parent_clus)]):
            ent = bytearray(32)
            e = nm.ljust(11).encode()
            ent[0:11] = e
            ent[11] = 0x10
            struct.pack_into('<H', ent, 20, cl >> 16)
            struct.pack_into('<H', ent, 26, cl & 0xFFFF)
            self.d[lba * BPS + idx * 32:lba * BPS + (idx + 1) * 32] = ent
        off = self.find_slot(parent_clus)
        ent = bytearray(32)
        ent[0:11] = name.upper().ljust(11).encode()
        ent[11] = 0x10
        struct.pack_into('<H', ent, 20, first >> 16)
        struct.pack_into('<H', ent, 26, first & 0xFFFF)
        self.d[off:off + 32] = ent
        return first

    def save(self):
        open(self.path, 'wb').write(self.d)


def main():
    disk, kernel, grub_root = sys.argv[1:4]
    ipc = os.path.join(grub_root, 'i386-pc')
    fat = Fat(disk, 2048)

    # write files: /KERNEL.BIN at root (grub.cfg points there)
    kernel_data = open(kernel, 'rb').read()
    fat.write_file(fat.root, 'KERNEL.BIN', kernel_data)
    print('wrote KERNEL.BIN', len(kernel_data))

    boot_grub = fat.mkdir(fat.root, 'BOOT')
    grub_dir = fat.mkdir(boot_grub, 'GRUB')
    cfg = (b'set timeout=0\nset default=0\n'
           b'menuentry "CatOS (i386)" {\n'
           b'    multiboot /KERNEL.BIN\n'
           b'    boot\n}\n')
    fat.write_file(grub_dir, 'GRUB.CFG', cfg)
    print('wrote /BOOT/GRUB/GRUB.CFG')
    fat.save()

    d = bytearray(open(disk, 'rb').read())
    # core.img into LBA 1.. (gap before partition at 2048)
    core = open('build/grub_embed/core.img', 'rb').read()
    assert 1 + (len(core) + BPS - 1) // BPS < 2048
    d[BPS:BPS + len(core)] = core
    # boot.img code into LBA 0, keep partition table + signature
    boot = open(os.path.join(ipc, 'boot.img'), 'rb').read()
    d[0:440] = boot[0:440]           # keep the 4-byte disk signature at 440
    # mark the partition bootable
    d[446] = 0x80
    open(disk, 'wb').write(d)
    print('installed GRUB boot.img + core.img (%d bytes), partition marked active' % len(core))

if __name__ == '__main__':
    main()
