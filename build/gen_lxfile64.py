#!/usr/bin/env python3
"""gen_lxfile64.py - gcc-compiled x86-64 ELF64 that exercises full FAT32 file
I/O through the 64-bit syscall bridge: openat(O_CREAT|O_TRUNC), write, lseek,
read, close, unlink."""
import os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
CC = os.environ.get("X64_CC", "x86_64-w64-mingw32-gcc")
SRC = os.path.join(HERE, "_lxfile64.c")
OBJ = os.path.join(HERE, "_lxfile64.o")
OUT = os.path.join(HERE, "lxfile64.elf")

C_SRC = r'''/* gcc-compiled x86-64 FAT32 file-I/O round-trip. */
static const char okmsg[] = "X64_FILE_IO_OK\n";
static const char payload[] = "HELLO64";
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
    for (int i = 15; i >= 0; i--) buf[16 - i] = h[(v >> (i * 4)) & 15];
    buf[17] = '\n';
    sc1(1, 1, (u64)buf, 18);
}

void _start(void) {
    u64 bad = 0;
    /* openat(AT_FDCWD=-100, "/x64io.tmp", O_RDWR|O_CREAT|O_TRUNC=0x242) */
    i64 fd = (i64)sc1(257, (u64)-100, (u64)"/x64io.tmp", 0x242);
    if (fd < 0) { put_hex(1); goto done; }
    if (sc1(1, (u64)fd, (u64)payload, 7) != 7) bad |= 2;
    if (sc1(8, (u64)fd, 0, 0) != 0) bad |= 4;         /* lseek(fd,0,SEEK_SET) */
    char rb[16];
    for (int i = 0; i < 16; i++) rb[i] = 0;
    if (sc1(0, (u64)fd, (u64)rb, 7) != 7) bad |= 8;   /* read(fd,rb,7) */
    if (rb[0] != 'H' || rb[1] != 'E' || rb[6] != '4') bad |= 16;
    if (sc1(3, (u64)fd, 0, 0) != 0) bad |= 32;        /* close */
    if (sc1(87, (u64)"/x64io.tmp", 0, 0) != 0) bad |= 64; /* unlink */
    if (!bad) sc1(1, 1, (u64)okmsg, sizeof(okmsg) - 1);
    else put_hex(bad);
done:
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
