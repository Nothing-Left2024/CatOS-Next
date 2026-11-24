#!/usr/bin/env python3
"""
make_iso.py - build a bootable catos.iso WITHOUT grub-mkrescue / xorriso.

Uses the real GRUB 2.06 El Torito boot image (build/sgd_eltorito.img)
as the no-emulation boot record, so kernels of any size work.  The ISO
filesystem carries the isofiles/ tree (/boot/kernel.bin,
/boot/grub/grub.cfg); GRUB itself reads the ISO9660 filesystem, loads
/boot/kernel.bin via multiboot and starts CatOS.

Layout (2048-byte logical blocks):
   0-15   system area (zeros)
   16     Primary Volume Descriptor
   17     Boot Record Volume Descriptor (El Torito)
   18     Volume Descriptor Set Terminator
   19-20  El Torito Boot Catalog
   21..   boot image (sgd_eltorito.img)
   36     root directory record
   37     BOOT directory record
   38     GRUB directory record
   39..   KERNEL.BIN
   ..     GRUB.CFG
   ..     L path table
   ..     M path table

Usage:  python make_iso.py
Inputs: build/kernel.bin, build/sgd_eltorito.img, isofiles/boot/grub/grub.cfg
Output: catos.iso
"""

import struct
import sys

BLOCK = 2048
SYSAREA = 16          # sectors 0-15
PVD_LBA = 16
BOOTREC_LBA = 17
TERM_LBA = 18
CATALOG_LBA = 19
# The GRUB 2.06 cdrom boot image (sgd_eltorito.img) carries its boot
# info table (BI_FILE = LBA of the boot image) with the ORIGINAL
# grub-mkrescue value 1398.  Patching BI_FILE breaks the image's
# checksum and GRUB refuses to read its own data -> "unknown
# filesystem".  So we place the boot image at exactly LBA 1398 and
# leave the boot info table untouched (proven bootable layout, same
# as build/catos_work.iso).
BOOTIMG_LBA = 1398
ROOTDIR_LBA = 36

BOOT_IMG = 'build/sgd_eltorito.img'
GRUB_CFG = 'isofiles/boot/grub/grub.cfg'


def pad(b, n, fill=b'\x00'):
    if len(b) > n:
        raise ValueError('data longer than %d bytes' % n)
    return b + fill * (n - len(b))


def iso_date(y=2026, m=10, d=14):
    return bytes([y - 1900, m, d, 0, 0, 0, 0])


def dw(v):
    return struct.pack('<I', v) + struct.pack('>I', v)


def wd(v):
    return struct.pack('<H', v) + struct.pack('>H', v)


def dir_record(lba, size, flags, name):
    """One ISO9660 directory record. name: bytes (b'\\x00' for root '.')."""
    nb = name if isinstance(name, bytes) else name.encode('ascii')
    rec = bytearray([33 + len(nb), 0])
    rec += dw(lba)
    rec += dw(size)
    rec += iso_date()
    rec += bytes([flags, 0, 0])
    rec += wd(1)                       # volume sequence number
    rec += bytes([len(nb)]) + nb
    if len(rec) % 2 == 1:
        rec += b'\x00'
        rec[0] += 1
    return bytes(rec)


def path_table_record(lba, parent, name, big_endian=False):
    """name is the bare directory name (b'.' for root)."""
    nb = name if isinstance(name, bytes) else name.encode('ascii')
    e = '>I' if big_endian else '<I'
    p = '>H' if big_endian else '<H'
    rec = bytearray([len(nb), 0]) + struct.pack(e, lba) + struct.pack(p, parent)
    rec += nb
    if len(rec) % 2 == 1:
        rec += b'\x00'
    return bytes(rec)


def pvd(vol_sectors, root_lba, lpt_lba, mpt_lba, pt_size):
    p = bytearray(BLOCK)
    p[0] = 1
    p[1:6] = b'CD001'
    p[6] = 1
    p[8:40] = b'CATOS'.ljust(32, b' ')
    p[40:72] = b'CATOS'.ljust(32, b' ')
    struct.pack_into('<I', p, 80, vol_sectors)
    struct.pack_into('>I', p, 84, vol_sectors)
    struct.pack_into('<H', p, 120, 1)
    struct.pack_into('>H', p, 122, 1)
    struct.pack_into('<H', p, 124, 1)
    struct.pack_into('>H', p, 126, 1)
    struct.pack_into('<H', p, 128, BLOCK)
    struct.pack_into('>H', p, 130, BLOCK)
    struct.pack_into('<I', p, 132, pt_size)
    struct.pack_into('>I', p, 136, pt_size)
    struct.pack_into('<I', p, 140, lpt_lba)
    struct.pack_into('>I', p, 148, mpt_lba)
    p[156:190] = dir_record(root_lba, BLOCK, 2, b'\x00')
    p[190:318] = b'CATOS'.ljust(128, b' ')
    p[574:702] = b'CATOS/1.0'.ljust(128, b' ')
    p[813:830] = b'2026101412000000\x00'
    p[830:847] = b'2026101412000000\x00'
    p[864:881] = b'2026101412000000\x00'
    p[881] = 1
    return bytes(p)


def terminator():
    t = bytearray(BLOCK)
    t[0] = 255
    t[1:6] = b'CD001'
    t[6] = 1
    return bytes(t)


def boot_record(catalog_lba):
    b = bytearray(BLOCK)
    b[0] = 0
    b[1:6] = b'CD001'
    b[6] = 1
    b[7:39] = b'EL TORITO SPECIFICATION'.ljust(32, b'\x00')
    struct.pack_into('<I', b, 71, catalog_lba)
    struct.pack_into('>I', b, 75, catalog_lba)
    return bytes(b)


def boot_catalog(boot_img_lba, boot_sectors):
    """El Torito boot catalog, SeaBIOS-compatible layout (matches
    grub-mkrescue): validation entry starts with header id 0x01 and
    carries the 0x55 0xAA signature at offset 30-31; the bootable
    entry stores the image LBA in the load_rba field (offset 8-11)
    which SeaBIOS reads, plus the img LBA fields for other BIOSes."""
    val = bytearray(32)
    val[0] = 0x01                          # header id
    val[2] = 0x01                          # platform: x86
    val[4:28] = b'CATOS CD BOOT'.ljust(24, b' ')
    val[30] = 0x55
    val[31] = 0xAA
    s = 0
    for i in range(0, 32, 2):
        s += struct.unpack_from('<H', val, i)[0]
    struct.pack_into('<H', val, 28, (0x10000 - s) & 0xFFFF)

    ent = bytearray(32)
    ent[0] = 0x88                          # bootable
    ent[1] = 0x00                          # media type: no emulation
    ent[2:4] = struct.pack('<H', 0)        # load segment 0x0000
    struct.pack_into('<H', ent, 6, boot_sectors)
    struct.pack_into('<I', ent, 8, boot_img_lba)   # load_rba (SeaBIOS)
    struct.pack_into('<I', ent, 12, boot_img_lba)  # img LBA little endian
    struct.pack_into('>I', ent, 16, boot_img_lba)  # img LBA big endian
    sec = pad(bytes(val) + bytes(ent), BLOCK)
    return sec + bytes(BLOCK)


def main():
    try:
        kernel = open('build/kernel.bin', 'rb').read()
        stage2 = open(BOOT_IMG, 'rb').read()
        grubcfg = open(GRUB_CFG, 'rb').read()
    except OSError as e:
        print('ERROR: %s (run "sh build.sh" first)' % e, file=sys.stderr)
        sys.exit(1)

    bsect = (len(stage2) + BLOCK - 1) // BLOCK
    ksec = (len(kernel) + BLOCK - 1) // BLOCK

    boot_lba = BOOTIMG_LBA

    bootdir_lba = ROOTDIR_LBA + 1          # 37
    grubdir_lba = bootdir_lba + 1          # 38
    kernel_lba = boot_lba + bsect          # right after the boot image
    grubcfg_lba = kernel_lba + ksec
    lpt_lba = grubcfg_lba + 1
    mpt_lba = lpt_lba + 1
    vol = mpt_lba + 1

    pt_size = (len(path_table_record(ROOTDIR_LBA, 1, b'.'))
               + len(path_table_record(bootdir_lba, 1, b'BOOT'))
               + len(path_table_record(grubdir_lba, 2, b'GRUB')))

    # directory records (lower-case names, matching what GRUB's default
    # prefix (cd)/boot/grub expects on a grub-mkrescue style disc)
    root_dir = pad(
        dir_record(ROOTDIR_LBA, BLOCK, 2, b'\x00')
        + dir_record(ROOTDIR_LBA, BLOCK, 2, b'\x01')
        + dir_record(bootdir_lba, BLOCK, 2, b'boot'),
        BLOCK)

    boot_dir = pad(
        dir_record(bootdir_lba, BLOCK, 2, b'\x00')
        + dir_record(ROOTDIR_LBA, BLOCK, 2, b'\x01')
        + dir_record(grubdir_lba, BLOCK, 2, b'grub')
        + dir_record(kernel_lba, len(kernel), 0, 'kernel.bin;1'),
        BLOCK)

    grub_dir = pad(
        dir_record(grubdir_lba, BLOCK, 2, b'\x00')
        + dir_record(bootdir_lba, BLOCK, 2, b'\x01')
        + dir_record(grubcfg_lba, len(grubcfg), 0, 'grub.cfg;1'),
        BLOCK)

    lpt = pad(path_table_record(ROOTDIR_LBA, 1, b'.')
              + path_table_record(bootdir_lba, 1, b'boot')
              + path_table_record(grubdir_lba, 2, b'grub'), BLOCK)
    mpt = pad(path_table_record(ROOTDIR_LBA, 1, b'.', True)
              + path_table_record(bootdir_lba, 1, b'boot', True)
              + path_table_record(grubdir_lba, 2, b'grub', True), BLOCK)

    iso = bytearray()
    iso += bytes(BLOCK) * SYSAREA
    iso += pvd(vol, ROOTDIR_LBA, lpt_lba, mpt_lba, pt_size)
    iso += boot_record(CATALOG_LBA)
    iso += terminator()                                     # volume descriptor set terminator
    iso += boot_catalog(boot_lba, bsect)
    iso += bytes(BLOCK) * (ROOTDIR_LBA - 21)            # 21..35 gap
    iso += root_dir                                     # 36
    iso += boot_dir                                     # 37
    iso += grub_dir                                     # 38
    iso += bytes(BLOCK) * (boot_lba - 39)               # 39..1397 gap
    iso += pad(stage2, bsect * BLOCK)                   # boot image @1398
    iso += pad(kernel, ksec * BLOCK)                    # KERNEL.BIN
    iso += pad(grubcfg, BLOCK)                          # GRUB.CFG
    iso += lpt
    iso += mpt

    assert len(iso) == vol * BLOCK, 'layout mismatch'
    with open('catos.iso', 'wb') as f:
        f.write(bytes(iso))
    print('OK -> catos.iso (%d bytes, GRUB stage2 %d sect @%d, '
          'kernel %d sect @%d)' % (len(iso), bsect, boot_lba, ksec, kernel_lba))


if __name__ == '__main__':
    main()
