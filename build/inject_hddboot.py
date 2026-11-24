#!/usr/bin/env python3
"""inject_hddboot.py - make a CatOS-formatted raw disk bootable with our own
two-stage bootloader (no GRUB).

Layout it creates:
  LBA 0      : stage1 (MBR code only; partition table + 0xAA55 preserved)
  LBA 1..4   : stage2 (2048 bytes)
  KERNEL_LBA : raw kernel.bin, KERNEL_SECTORS long

By default the kernel goes right after the FAT32 volume: fat_mkfs() keeps a
tail reservation (KERNEL_RESERVE_SECS) outside the volume precisely so the
kernel image cannot collide with filesystem data.  Pass an explicit LBA as
the 5th argument to override.

stage2 has two installer-patchable parameters at fixed offsets:
  0x600 = kernel start LBA (4 bytes LE)
  0x604 = kernel sector count (4 bytes LE)

Usage:
  python build/inject_hddboot.py <disk.img> <kernel.bin> <stage1.bin> <stage2.bin> [kernel_lba]
"""
import struct
import sys

BPS = 512


def default_kernel_lba(d):
    """First sector past the FAT32 volume described by the MBR + its BPB."""
    part_start = struct.unpack_from('<I', d, 446 + 8)[0]
    if part_start == 0:
        raise SystemExit('disk has no partition table - format it first')
    vol_secs = struct.unpack_from('<I', d, part_start * BPS + 0x20)[0]
    return part_start + vol_secs


def main():
    disk, kernel, s1, s2 = sys.argv[1:5]

    kd = open(kernel, 'rb').read()
    sectors = (len(kd) + BPS - 1) // BPS
    kd = kd + b'\0' * (sectors * BPS - len(kd))

    d = bytearray(open(disk, 'rb').read())
    total = len(d) // BPS
    kernel_lba = int(sys.argv[5]) if len(sys.argv) > 5 else default_kernel_lba(d)
    if kernel_lba + sectors > total:
        raise SystemExit('kernel does not fit: need LBA %d + %d, disk has %d'
                         % (kernel_lba, sectors, total))

    # stage1: only the boot code.  Stop at 0x1A0 so the CatOS resource tag
    # written by the installer survives, and never touch the partition table
    # (0x1BE..0x1FD) or 0xAA55.
    boot = open(s1, 'rb').read()
    assert len(boot) == BPS and boot[510:512] == b'\x55\xaa'
    if any(boot[0x1A0:0x1BE]):
        raise SystemExit('stage1 now extends into the resource-tag area')
    d[0:0x1A0] = boot[0:0x1A0]
    d[446] = 0x80                 # mark partition 0 active (BIOS boot flag)

    # stage2 at LBA 1 (4 sectors), patch kernel LBA + sector count
    st2 = bytearray(open(s2, 'rb').read())
    assert len(st2) >= 0x608
    struct.pack_into('<I', st2, 0x600, kernel_lba)
    struct.pack_into('<I', st2, 0x604, sectors)
    d[BPS:BPS + len(st2)] = st2

    # kernel at the fixed LBA
    d[kernel_lba * BPS:kernel_lba * BPS + len(kd)] = kd

    open(disk, 'wb').write(d)
    print('injected: stage1@0 stage2@1 kernel@%d (%d sectors / %d bytes)'
          % (kernel_lba, sectors, len(kd)))


if __name__ == '__main__':
    main()
