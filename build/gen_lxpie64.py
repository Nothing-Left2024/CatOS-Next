#!/usr/bin/env python3
"""gen_lxpie64.py - build a minimal ET_DYN (PIE) x86-64 ELF64 that exercises
R_X86_64_RELATIVE relocations and the SysV auxv passed by elf64.c.

The program loads a pointer `ptr` (patched by the loader to bias+msg_va), then
write(1, *ptr, 15); exit(0).  If the loader fails to apply the relocation,
*ptr is 0 and write returns -EFAULT (no banner).
"""
import os, struct

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "lxpie64.elf")

MSG = b"PIE64_RELOC_OK\n"          # 15 bytes

CODE_OFF  = 0xB0
PTR_OFF   = 0xE0
MSG_OFF   = 0xE8
RELA_OFF  = 0xF8
DYN_OFF   = 0x110
TOTAL     = 0x150

# lea ptr(%rip),%rbx ; mov (%rbx),%rsi ; mov $1,%rax ; mov $1,%rdi
# mov $15,%rdx ; syscall ; mov $60,%rax ; xor %rdi,%rdi ; syscall
code = bytearray()
code += b"\x48\x8d\x1d" + struct.pack("<i", PTR_OFF - (CODE_OFF + 7))
code += b"\x48\x8b\x33"
code += b"\x48\xc7\xc0\x01\x00\x00\x00"
code += b"\x48\xc7\xc7\x01\x00\x00\x00"
code += b"\x48\xc7\xc2" + struct.pack("<i", len(MSG))
code += b"\x0f\x05"
code += b"\x48\xc7\xc0\x3c\x00\x00\x00"
code += b"\x48\x31\xff"
code += b"\x0f\x05"
assert len(code) <= PTR_OFF - CODE_OFF

buf = bytearray(TOTAL)
buf[CODE_OFF:CODE_OFF + len(code)] = code
# ptr initially 0; loader writes (bias + MSG_OFF) here via R_X86_64_RELATIVE
struct.pack_into("<Q", buf, PTR_OFF, 0)
buf[MSG_OFF:MSG_OFF + len(MSG)] = MSG
# one Elf64_Rela: r_offset=PTR_OFF, r_info=R_X86_64_RELATIVE(8), r_addend=MSG_OFF
struct.pack_into("<QQq", buf, RELA_OFF, PTR_OFF, 8, MSG_OFF)
# .dynamic entries
dyn = [
    (7, RELA_OFF), (8, 24), (9, 24), (0, 0)   # DT_RELA / RELASZ / RELAENT / NULL
]
for i, (tag, val) in enumerate(dyn):
    struct.pack_into("<qQ", buf, DYN_OFF + i * 16, tag, val)

ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + b"\0" * 8
eh = struct.pack("<16sHHIQQQIHHHHHH", ident,
                 3, 62, 1,                   # ET_DYN, EM_X86_64
                 CODE_OFF, 64, 0, 0, 64, 56, 2, 0, 0, 0)  # e_entry, e_phoff=64
# PT_LOAD (RWX, entire file, vaddr == offset), PT_DYNAMIC
ph_load = struct.pack("<IIQQQQQQ", 1, 7, 0, 0, 0, TOTAL, TOTAL, 0x1000)
ph_dyn  = struct.pack("<IIQQQQQQ", 2, 6, DYN_OFF, DYN_OFF, DYN_OFF,
                      len(dyn) * 16, len(dyn) * 16, 8)
assert len(eh) == 64 and len(ph_load) == 56 and CODE_OFF == 64 + 2 * 56

buf[0:64] = eh
buf[64:120] = ph_load
buf[120:176] = ph_dyn
open(OUT, "wb").write(buf)
print("OK -> %s (%d bytes, ET_DYN, 1 R_X86_64_RELATIVE)" % (OUT, len(buf)))
