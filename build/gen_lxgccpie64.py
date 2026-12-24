#!/usr/bin/env python3
"""gen_lxgccpie64.py - compile a real gcc x86-64 PIE with an absolute pointer
that becomes an R_X86_64_RELATIVE dynamic relocation.

The host MinGW gcc emits PE/COFF; coff_to_elf64.py --pie converts it to an
ET_DYN ELF64 with a PT_DYNAMIC/.rela.dyn section.  The `volatile` pointer in
.data forces an IMAGE_REL_AMD64_ADDR64 COFF relocation, which becomes
R_X86_64_RELATIVE.  If the loader fails to apply it, *ptr is 0 and write()
returns -EFAULT (no banner).
"""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
CC = os.environ.get("X64_CC", "x86_64-w64-mingw32-gcc")
SRC = os.path.join(HERE, "_lxgccpie64.c")
OBJ = os.path.join(HERE, "_lxgccpie64.o")
OUT = os.path.join(HERE, "lxgccpie64.elf")

C_SRC = r'''/* gcc-compiled x86-64 PIE with an absolute R_X86_64_RELATIVE pointer. */
static const char msg[] = "GCC_PIE_RELOC_OK\n";
static const char *volatile ptr = msg;

typedef unsigned long long u64;
static u64 sc1(u64 nr, u64 a1, u64 a2, u64 a3) {
    u64 ret;
    __asm__ volatile ("syscall" : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3)
        : "rcx", "r11", "memory");
    return ret;
}

void _start(void) {
    const char *p = ptr;       /* loaded from .data (patched by loader) */
    sc1(1, 1, (u64)p, sizeof(msg) - 1);
    __asm__ volatile ("syscall" : : "a"(60L), "D"(0L)
        : "rcx", "r11", "memory");
    __builtin_unreachable();
}
'''


def main():
    open(SRC, "w").write(C_SRC)
    subprocess.check_call([CC, "-m64", "-nostdlib", "-ffreestanding", "-O2",
                           "-c", SRC, "-o", OBJ])
    subprocess.check_call([sys.executable, os.path.join(HERE, "coff_to_elf64.py"),
                           "--pie", OBJ, OUT])
    print("OK -> %s" % OUT)


if __name__ == "__main__":
    main()
