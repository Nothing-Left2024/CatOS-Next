#!/usr/bin/env python3
"""gen_lxhello64.py - emit a minimal static x86-64 ELF64 Linux-ABI test binary.

ET_EXEC / EM_X86_64 / one PT_LOAD at 0x400000, x86-64 SysV code that calls
write(1, msg, len) then exit(0) via `syscall` (rax=nr, rdi/rsi/rdx=args).
The loader identity-maps the low 1 GiB, so p_vaddr == physical address.
"""
import os, struct

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "lxhello64.elf")


def main():
    msg = b"HELLO_ELF64_SYSCALL\n"
    # Offsets:
    #  0..6   mov $1,%rax        (write)
    #  7..13  mov $1,%rdi        (stdout)
    # 14..20  lea msg(%rip),%rsi (disp32 at 17..20)
    # 22..28  mov $len,%rdx
    # 29..30  syscall
    # 31..37  mov $60,%rax       (exit)
    # 38..40  xor %rdi,%rdi
    # 41..42  syscall
    # 43     hlt
    code = bytearray([
        0x48, 0xc7, 0xc0, 0x01, 0x00, 0x00, 0x00,
        0x48, 0xc7, 0xc7, 0x01, 0x00, 0x00, 0x00,
        0x48, 0x8d, 0x35, 0, 0, 0, 0,
        0x48, 0xc7, 0xc2, len(msg), 0x00, 0x00, 0x00,
        0x0f, 0x05,
        0x48, 0xc7, 0xc0, 0x3c, 0x00, 0x00, 0x00,
        0x48, 0x31, 0xff,
        0x0f, 0x05,
        0xf4,
    ])
    assert len(code) == 43
    disp = len(code) - 21          # msg addr - RIP of lea's next insn (21)
    code[17:21] = struct.pack("<i", disp)
    seg = bytes(code) + msg

    base = 0x00400000
    ehsize, phentsize, phnum = 64, 56, 1
    phoff = ehsize
    data_off = phoff + phentsize * phnum
    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
    eh = struct.pack("<16sHHIQQQIHHHHHH", ident, 2, 62, 1,
                     base + data_off, phoff, 0, 0,
                     ehsize, phentsize, phnum, 0, 0, 0)
    assert len(eh) == 64
    ph = struct.pack("<IIQQQQQQ", 1, 5, data_off,
                     base + data_off, base + data_off,
                     len(seg), len(seg), 0x1000)
    assert len(ph) == 56
    open(OUT, "wb").write(eh + ph + seg)
    print("OK -> %s (%d bytes, entry=%#x)" % (OUT, ehsize + phentsize + len(seg),
                                             base + data_off))


if __name__ == "__main__":
    main()
