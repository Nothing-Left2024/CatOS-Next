#!/usr/bin/env python3
"""gen_lxgcc64.py - compile a real x86-64 C program into a static ELF64.

The host MinGW toolchain emits PE/COFF only; we compile freestanding C with
inline Linux-ABI syscalls, then convert the .o to ELF64 ET_EXEC via
coff_to_elf64.py.  This proves the ELF64 loader runs actual gcc-generated
64-bit code (not just hand-assembled bytes).
"""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
CC = os.environ.get("X64_CC", "x86_64-w64-mingw32-gcc")
SRC = os.path.join(HERE, "_lxgcc64.c")
OBJ = os.path.join(HERE, "_lxgcc64.o")
OUT = os.path.join(HERE, "lxgcc64.elf")

C_SRC = r'''/* Freestanding x86-64 Linux-ABI test compiled by host gcc. */
static const char m1[] = "GCC_X64_ELF64_OK\n";
static const char m2[] = "X64_SYSCALL_CHAIN\n";

typedef unsigned long long u64;

static u64 sc1(u64 nr, u64 a1, u64 a2, u64 a3) {
    u64 ret;
    __asm__ volatile ("syscall" : "=a"(ret)
        : "a"(nr), "D"(a1), "S"(a2), "d"(a3)
        : "rcx", "r11", "memory");
    return ret;
}

static void put_hex(u64 v) {
    char buf[18];
    const char *h = "0123456789abcdef";
    buf[0] = ' ';
    for (int i = 15; i >= 0; i--) { buf[16 - i] = h[(v >> (i * 4)) & 15]; }
    buf[17] = '\n';
    sc1(1, 1, (u64)buf, 18);
}

void _start(void) {
    sc1(1, 1, (u64)m1, sizeof(m1) - 1);
    u64 pid = sc1(39, 0, 0, 0);          /* getpid -> 1 */
    u64 brk = sc1(12, 0, 0, 0);          /* brk(0) */
    put_hex(pid);
    put_hex(brk);
    if (pid == 1)
        sc1(1, 1, (u64)m2, sizeof(m2) - 1);
    __asm__ volatile ("syscall" : : "a"(60L), "D"(0L) : "rcx", "r11", "memory");
    __builtin_unreachable();
}
'''


def main():
    open(SRC, "w").write(C_SRC)
    subprocess.check_call([CC, "-m64", "-nostdlib", "-ffreestanding", "-O2",
                           "-c", SRC, "-o", OBJ])
    subprocess.check_call([sys.executable, os.path.join(HERE, "coff_to_elf64.py"),
                           OBJ, OUT])
    print("OK -> %s" % OUT)


if __name__ == "__main__":
    main()
