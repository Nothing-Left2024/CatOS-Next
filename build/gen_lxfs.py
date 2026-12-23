#!/usr/bin/env python3
"""gen_lxfs.py - emit a static i386 ELF32 Linux-ABI test binary exercising L3
file/memory/path syscalls: open/read/write/close/stat/getdents64/mmap2/mprotect/munmap/getcwd/access/
clock_gettime/times/dup/dup2/mkdir/rmdir/rename/unlink.

Uses nasm -f bin (position-independent: call/pop base, all data via [ebp+rel])
wrapped in a minimal ET_EXEC/EM_386 ELF32 header.  The kernel loader rebases
PT_LOAD to USER_HIGH_BASE, so PC-relative addressing is mandatory.

Expected output on CatOS serial console:
  L3_STAT_OK
  L3_DENTS_OK
  <first line of /etc/startmenu>
  L3_FILE_OK
"""
import os, struct, subprocess

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "lxtest_file.elf")
ASM = os.path.join(HERE, "_lxtest_pin.asm")
BIN = os.path.join(HERE, "_lxtest_pin.bin")

SRC = r"""
BITS 32
org 0
    call base
base:
    pop ebp
    ; ---- stat("/etc/startmenu", &st) -> 106 ----
    mov eax, 106
    lea ebx, [ebp + path - base]
    lea ecx, [ebp + st - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex
    ; check st_size > 0 (offset 28 in Linux i386 stat: 7 uint32 before st_size)
    mov edx, [ebp + st - base + 28]
    test edx, edx
    jz fail
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + s_stat - base]
    mov edx, s_stat_len
    int 0x80

    ; ---- open("/etc", O_RDONLY) -> 5, then getdents64 ----
    mov eax, 5
    lea ebx, [ebp + dirpath - base]
    xor ecx, ecx
    xor edx, edx
    int 0x80
    test eax, eax
    jl fail
    mov [ebp + dfd - base], eax
    mov eax, 220
    mov ebx, eax
    mov ebx, [ebp + dfd - base]
    lea ecx, [ebp + dents - base]
    mov edx, 512
    int 0x80
    test eax, eax
    jle fail
    mov eax, 6
    mov ebx, [ebp + dfd - base]
    int 0x80
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + s_dents - base]
    mov edx, s_dents_len
    int 0x80

    ; ---- open("/etc/startmenu", O_RDONLY) -> 5 ----
    mov eax, 5
    lea ebx, [ebp + path - base]
    xor ecx, ecx
    xor edx, edx
    int 0x80
    mov [ebp + fd - base], eax
    mov [ebp + rc - base], eax
    test eax, eax
    jl fail_hex

    ; ---- read(fd, buf, 200) -> 3 ----
    mov eax, 3
    mov ebx, [ebp + fd - base]
    lea ecx, [ebp + buf - base]
    mov edx, 200
    int 0x80
    mov [ebp + nread - base], eax
    mov [ebp + rc - base], eax
    test eax, eax
    jle fail_hex

    ; ---- write(1, buf, nread) -> 4 ----
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + buf - base]
    mov edx, [ebp + nread - base]
    int 0x80

    ; ---- close(fd) -> 6 ----
    mov eax, 6
    mov ebx, [ebp + fd - base]
    int 0x80

    ; ---- mmap2(0, 4096, RW, PRIVATE|ANON, -1, 0) -> 192 ----
    ; ebp is our PIC base AND mmap2's 6th arg, so save/restore around int80.
    push ebp
    mov eax, 192
    xor ebx, ebx            ; addr=0
    mov ecx, 4096           ; len
    mov edx, 3              ; PROT_READ|WRITE
    mov esi, 0x22           ; MAP_PRIVATE|MAP_ANONYMOUS
    mov edi, -1             ; fd
    xor ebp, ebp            ; pgoffset=0
    int 0x80
    pop ebp
    mov [ebp + mmaddr - base], eax
    cmp eax, 0x40000000
    jb fail_hex

    ; ---- mprotect(mmaddr, 4096, PROT_READ) -> 125 ----
    mov eax, 125
    mov ebx, [ebp + mmaddr - base]
    mov ecx, 4096
    mov edx, 1
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex

    ; ---- munmap(mmaddr, 4096) -> 91 ----
    mov eax, 91
    mov ebx, [ebp + mmaddr - base]
    mov ecx, 4096
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex

    ; ---- getcwd(buf, 128) -> 183 ----
    mov eax, 183
    lea ebx, [ebp + cwdbuf - base]
    mov ecx, 128
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jle fail_hex

    ; ---- access("/etc/startmenu", F_OK) -> 33 ----
    mov eax, 33
    lea ebx, [ebp + path - base]
    xor ecx, ecx
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex

    ; ---- clock_gettime(CLOCK_MONOTONIC=1, &ts) -> 265 ----
    mov eax, 265
    mov ebx, 1
    lea ecx, [ebp + ts - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex
    mov edx, [ebp + ts - base]
    test edx, edx
    jz fail

    ; ---- times(&tms) -> 43 ----
    mov eax, 43
    lea ebx, [ebp + tms - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jl fail_hex

    ; ---- dup(1) -> 41, dup2(dupfd, 5) -> 63, write via both, close ----
    mov eax, 41
    mov ebx, 1
    int 0x80
    mov [ebp + dupfd - base], eax
    mov [ebp + rc - base], eax
    test eax, eax
    jl fail_hex
    mov eax, 63
    mov ebx, [ebp + dupfd - base]
    mov ecx, 5
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jl fail_hex
    mov eax, 4
    mov ebx, 5
    lea ecx, [ebp + s_dup - base]
    mov edx, s_dup_len
    int 0x80
    mov eax, 6
    mov ebx, 5
    int 0x80
    mov eax, 6
    mov ebx, [ebp + dupfd - base]
    int 0x80

    ; ---- mkdir("/tdir") -> 39, rmdir("/tdir") -> 40 ----
    mov eax, 39
    lea ebx, [ebp + tdir - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex
    mov eax, 40
    lea ebx, [ebp + tdir - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex

    ; ---- open("/tf1", O_WRONLY|O_CREAT), write, close ----
    mov eax, 5
    lea ebx, [ebp + tf1 - base]
    mov ecx, 0x41
    xor edx, edx
    int 0x80
    mov [ebp + tfd - base], eax
    mov [ebp + rc - base], eax
    test eax, eax
    jl fail_hex
    mov eax, 4
    mov ebx, [ebp + tfd - base]
    lea ecx, [ebp + s_tf - base]
    mov edx, s_tf_len
    int 0x80
    mov eax, 6
    mov ebx, [ebp + tfd - base]
    int 0x80

    ; ---- rename("/tf1", "/tf2") -> 38, unlink("/tf2") -> 10 ----
    mov eax, 38
    lea ebx, [ebp + tf1 - base]
    lea ecx, [ebp + tf2 - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex
    mov eax, 10
    lea ebx, [ebp + tf2 - base]
    int 0x80
    mov [ebp + rc - base], eax
    test eax, eax
    jnz fail_hex

    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + s_ok - base]
    mov edx, s_ok_len
    int 0x80
    xor ebx, ebx
    mov eax, 1
    int 0x80
fail:
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + s_fail - base]
    mov edx, s_fail_len
    int 0x80
    mov ebx, 1
    mov eax, 1
    int 0x80
fail_hex:
    ; print "RC=" then 8 hex digits of [rc]
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + s_rc - base]
    mov edx, s_rc_len
    int 0x80
    mov esi, [ebp + rc - base]
    mov edi, 8
.hexloop:
    rol esi, 4
    mov eax, esi
    and eax, 0xf
    lea ebx, [ebp + hexdig - base]
    mov al, [ebx + eax]
    mov [ebp + hexchr - base], al
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + hexchr - base]
    mov edx, 1
    int 0x80
    dec edi
    jnz .hexloop
    mov eax, 4
    mov ebx, 1
    lea ecx, [ebp + nl - base]
    mov edx, 1
    int 0x80
    mov ebx, 1
    mov eax, 1
    int 0x80

path:     db "/etc/startmenu", 0
dirpath:  db "/etc", 0
tdir:     db "/tdir", 0
tf1:      db "/tf1", 0
tf2:      db "/tf2", 0
s_dup:    db "L3_DUP_OK", 10
s_dup_len equ $-s_dup
s_tf:     db "HI", 10
s_tf_len  equ $-s_tf
s_stat:   db "L3_STAT_OK", 10
s_stat_len equ $-s_stat
s_dents:  db "L3_DENTS_OK", 10
s_dents_len equ $-s_dents
s_ok:     db "L3_FILE_OK", 10
s_ok_len  equ $-s_ok
s_fail:   db "L3_FILE_FAIL", 10
s_fail_len equ $-s_fail
s_rc:     db "RC="
s_rc_len  equ $-s_rc
hexdig:   db "0123456789ABCDEF"
hexchr:   db 0
nl:       db 10
rc:       dd 0
mmaddr:   dd 0
cwdbuf:   times 128 db 0
fd:       dd 0
dfd:      dd 0
tfd:      dd 0
dupfd:    dd 0
nread:    dd 0
ts:       times 2 dd 0
tms:      times 4 dd 0
st:       times 68 db 0
dents:    times 512 db 0
buf:      times 256 db 0
"""


def main():
    open(ASM, "w", encoding="utf-8").write(SRC)
    r = subprocess.run(["nasm", "-f", "bin", ASM, "-o", BIN],
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        raise RuntimeError("nasm failed:\n" + r.stderr.decode(errors="replace"))
    seg = open(BIN, "rb").read()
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
    print("OK -> %s (%d bytes)" % (OUT, ehsize + phentsize + len(seg)))


if __name__ == "__main__":
    main()
