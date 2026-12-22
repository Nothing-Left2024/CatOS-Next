#!/usr/bin/env python3
"""gen_lxhello.py - emit a minimal static i386 ELF32 Linux-ABI test binary.

ET_EXEC / EM_386 / one PT_LOAD, position-independent code that calls
write(1, "HELLO_LINUX_ABI_ELF\\n", len) then exit(0) via int 0x80 with
Linux i386 register arguments (L1/L2 acceptance fixture).  The loader rebases
PT_LOAD to USER_HIGH_BASE, so the code uses call/pop to obtain its own EIP.
"""
import os, struct

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "hello_linux.elf")


def main():
    msg = b"HELLO_LINUX_ABI_ELF\n"
    # [0..4] call+0, [5] pop ecx (=6), [6..8] add ecx,imm8,
    # [9..13] mov eax,4, [14..18] mov ebx,1, [19..23] mov edx,len,
    # [24..25] int80, [26..30] mov eax,1, [31..32] xor ebx,ebx, [33..34] int80
    code = bytes([
        0xE8,0x00,0x00,0x00,0x00,
        0x59,
        0x83,0xC1,0x00,
        0xB8,0x04,0x00,0x00,0x00,
        0xBB,0x01,0x00,0x00,0x00,
        0xBA,len(msg),0x00,0x00,0x00,
        0xCD,0x80,
        0xB8,0x01,0x00,0x00,0x00,
        0x31,0xDB,
        0xCD,0x80,
    ])
    assert len(code) == 35
    delta = len(code) - 6  # msg addr - ecx (ecx = 6 after pop)
    assert delta < 128
    code = code[:8] + bytes([delta]) + code[9:]
    seg = code + msg
    base = 0x08048000
    ehsize, phentsize, phnum = 52, 32, 1
    phoff = ehsize
    data_off = phoff + phentsize * phnum
    ident = b"\x7fELF" + bytes([1, 1, 1, 0]) + bytes(8)
    eh = struct.pack("<16sHHIIIIIHHHHHH", ident, 2, 3, 1,
                     base + data_off, phoff, 0, 0,
                     ehsize, phentsize, phnum, 0, 0, 0)
    ph = struct.pack("<IIIIIIII", 1, data_off, base + data_off,
                     base + data_off, len(seg), len(seg), 5, 0x1000)
    open(OUT, "wb").write(eh + ph + seg)
    print("OK -> %s (%d bytes, entry=%#x)" % (OUT, ehsize + phentsize + len(seg),
                                             base + data_off))


if __name__ == "__main__":
    main()
