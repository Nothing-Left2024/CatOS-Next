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
static const char m3[] = "X64_HEAP_MMAP_OK\n";
static const char m4[] = "X64_STAT_TIME_OK\n";

typedef unsigned long long u64;
typedef long long i64;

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
    u64 brk0 = sc1(12, 0, 0, 0);         /* brk(0) */
    put_hex(pid);
    put_hex(brk0);
    if (pid == 1)
        sc1(1, 1, (u64)m2, sizeof(m2) - 1);

    /* brk heap: grow 8 KiB, verify 64-bit load/store round-trip */
    u64 heap = sc1(12, brk0 + 0x2000, 0, 0);
    u64 *hp = (u64 *)heap;
    hp[0] = 0x1122334455667788ULL;
    hp[1] = 0x8877665544332211ULL;
    /* anonymous mmap 4 KiB, verify 64-bit load/store round-trip */
    u64 mem = sc1(9, 0, 4096, 0);
    u64 *mp = (u64 *)mem;
    mp[0] = 0xdeadbeefcafebabeULL;
    if (heap >= 0x02000000ULL && hp[0] == 0x1122334455667788ULL &&
        hp[1] == 0x8877665544332211ULL &&
        mem >= 0x02000000ULL && mp[0] == 0xdeadbeefcafebabeULL)
        sc1(1, 1, (u64)m3, sizeof(m3) - 1);

    /* x86-64 struct stat (144B), st_mode at offset 24, S_IFCHR=0x2000 */
    u64 st[18];
    for (int i = 0; i < 18; i++) st[i] = 0;
    i64 fr = (i64)sc1(5, 1, (u64)st, 0);           /* fstat(1) */
    u64 mode = *(unsigned int *)((char *)st + 24);
    u64 ts[2] = {0, 0};
    i64 cr = (i64)sc1(228, 1, (u64)ts, 0);         /* clock_gettime */
    char rnd[8];
    i64 gr = (i64)sc1(318, (u64)rnd, 8, 0);        /* getrandom */
    if (fr == 0 && (mode & 0xf000) == 0x2000 &&
        cr == 0 && ts[0] > 0 && gr == 8)
        sc1(1, 1, (u64)m4, sizeof(m4) - 1);
    put_hex(heap);
    put_hex(mem);
    put_hex(ts[0]);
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
