#!/usr/bin/env python3
"""mkce.py - wrap a raw flat binary into a CatOS Executable (.ce).

usage: python mkce.py in.bin out.ce bss_size api_offset [kind]

bss_size and api_offset are hex (with or without 0x prefix), as printed
by objdump (-h .bss size) and nm (__ce_api address).  The .ce file is a
20-byte header ("CE01", entry, bss, api, image_size) followed by the raw
image; the kernel loads it at 16 MiB, zeroes the bss, writes the
system-call table pointer into the api slot and jumps to offset 0.

The entry field is always 0 (ce_main sits at image offset 0); its high
byte carries the program kind so a file manager can pick between a
terminal window and a CDE window: 0 = console, 1 = GUI.
"""
import struct
import sys


def to_int(s: str) -> int:
    s = s.strip().lower()
    if s.startswith("0x"):
        return int(s, 16)
    return int(s, 16)  # objdump/nm print hex without the prefix


def main() -> None:
    if len(sys.argv) not in (5, 6):
        print("usage: mkce.py in.bin out.ce bss_size api_offset [kind]")
        sys.exit(1)
    with open(sys.argv[1], "rb") as f:
        data = f.read()
    bss = to_int(sys.argv[3])
    api = to_int(sys.argv[4])
    kind = int(sys.argv[5]) if len(sys.argv) == 6 else 0
    if kind < 0 or kind > 255:
        print("error: kind must be 0..255")
        sys.exit(1)
    entry = kind << 24
    if len(data) > 0x40000:
        print("error: image too big (%d bytes, max %d)" % (len(data), 0x40000))
        sys.exit(1)
    hdr = b"CE01" + struct.pack("<IIII", entry, bss, api, len(data))
    with open(sys.argv[2], "wb") as f:
        f.write(hdr + data)
    print("%s: image=%d bss=0x%x api_off=0x%x kind=%d"
          % (sys.argv[2], len(data), bss, api, kind))


if __name__ == "__main__":
    main()
