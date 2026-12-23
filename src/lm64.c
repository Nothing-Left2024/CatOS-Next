/* lm64.c - 64-bit user-mode execution + Linux x86-64 syscall bridge.
 *
 * Sets up an IA-32e 4-level PML4 identity map for the low 1 GiB (2-MiB
 * pages, user-accessible) and hands a 64-bit user program to lm64_run() in
 * lm64.s.  Every user `syscall` traps into 64-bit ring-0, is marshalled into
 * the C-visible lm64_regs struct, and is serviced by lm64_syscall_handle()
 * back in the 32-bit kernel, so all existing kernel APIs are available.
 *
 * This is the foundation for the ELF64 loader and, ultimately, Linux x86-64
 * user space.
 */
#include <stdint.h>
#include "longmode.h"
#include "lm64.h"
#include "vga.h"
#include "io.h"
#include "linux_abi.h"

/* 4-level IA-32e tables, aligned to their hardware requirements. */
static uint64_t lm64_pml4[512] __attribute__((aligned(4096)));
static uint64_t lm64_pdpt[512] __attribute__((aligned(4096)));
static uint64_t lm64_pd[512]   __attribute__((aligned(4096)));

/* Fixed, identity-mapped scratch area below the kernel image (0x1000000)
 * and above boot/multiboot structures (< 1 MiB). */
#define LM64_USER_CODE  0x00800000u
#define LM64_USER_MSG   0x00801000u
#define LM64_USER_STACK 0x00802000u

int lm64_run(uint32_t pml4_phys, uint32_t user_entry, uint32_t user_rsp);

/* Syscall frame written by lm64.s:_lm64_syscall, read/written by C.
 * Field order must match the byte offsets in lm64.s. */
typedef struct {
    uint64_t rax;                 /* syscall nr on entry, return value on exit */
    uint64_t rdi, rsi, rdx;       /* args 1..3 */
    uint64_t r10, r8, r9;         /* args 4..6 */
    uint64_t rcx;                 /* return RIP */
    uint64_t r11;                 /* return RFLAGS */
    uint64_t rsp;                 /* user RSP */
} lm64_regs_t;
lm64_regs_t lm64_regs;

/* Linux x86-64 syscall numbers (arch/x86/entry/syscalls/syscall_64.tbl). */
#define NR64_READ            0
#define NR64_WRITE           1
#define NR64_OPEN            2
#define NR64_CLOSE           3
#define NR64_STAT            4
#define NR64_FSTAT           5
#define NR64_LSEEK           8
#define NR64_MMAP            9
#define NR64_MPROTECT        10
#define NR64_MUNMAP          11
#define NR64_BRK             12
#define NR64_RT_SIGACTION    13
#define NR64_RT_SIGPROCMASK  14
#define NR64_ACCESS          21
#define NR64_DUP             32
#define NR64_DUP2            33
#define NR64_GETPID          39
#define NR64_EXIT            60
#define NR64_UNAME           63
#define NR64_FCNTL           72
#define NR64_GETCWD          79
#define NR64_CHDIR           80
#define NR64_MKDIR           83
#define NR64_RMDIR           84
#define NR64_UNLINK          87
#define NR64_GETTIMEOFDAY    96
#define NR64_TIMES           100
#define NR64_ARCH_PRCTL      158
#define NR64_GETTID          186
#define NR64_SET_TID_ADDRESS 218
#define NR64_EXIT_GROUP      231
#define NR64_SET_ROBUST_LIST 273
#define NR64_PRLIMIT64       302
#define NR64_GETRANDOM       318

static void lm64_com1_write(const char *buf, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        for (int w = 0; w < 10000; w++) if (inb(0x3F8 + 5) & 0x20) break;
        outb(0x3F8, (uint8_t)buf[i]);
    }
}

/* Map an x86-64 syscall number to the i386 number handled by linux_syscall().
 * Only calls whose argument/struct ABI is identical between i386 and x86-64
 * are mapped here; 64-bit-specific calls are handled explicitly below. */
static int x64_to_i386(uint64_t nr) {
    switch (nr) {
    case NR64_READ:          return __NR_read;
    case NR64_OPEN:          return __NR_open;
    case NR64_CLOSE:         return __NR_close;
    case NR64_LSEEK:         return __NR_lseek;
    case NR64_MPROTECT:      return __NR_mprotect;
    case NR64_MUNMAP:        return __NR_munmap;
    case NR64_BRK:           return __NR_brk;
    case NR64_ACCESS:        return __NR_access;
    case NR64_DUP:           return __NR_dup;
    case NR64_DUP2:          return __NR_dup2;
    case NR64_UNAME:         return __NR_uname;
    case NR64_FCNTL:         return __NR_fcntl;
    case NR64_GETCWD:        return __NR_getcwd;
    case NR64_CHDIR:         return __NR_chdir;
    case NR64_MKDIR:         return __NR_mkdir;
    case NR64_RMDIR:         return __NR_rmdir;
    case NR64_UNLINK:        return __NR_unlink;
    case NR64_TIMES:         return __NR_times;
    default:                 return -1;
    }
}

/* Called from 32-bit compatibility mode (_lm64_sc32) with the syscall frame
 * already in lm64_regs.  Returns 0 to resume the user program via iretq,
 * nonzero to tear down long mode and return to the original C caller. */
int lm64_syscall_handle(void) {
    uint64_t nr = lm64_regs.rax;
    /* x86-64 ABI args: rdi, rsi, rdx, r10, r8, r9 (all < 4 GiB in our map). */
    uint32_t a[6] = {
        (uint32_t)lm64_regs.rdi, (uint32_t)lm64_regs.rsi,
        (uint32_t)lm64_regs.rdx, (uint32_t)lm64_regs.r10,
        (uint32_t)lm64_regs.r8,  (uint32_t)lm64_regs.r9
    };

    switch (nr) {
    case NR64_WRITE: {
        uint64_t fd = lm64_regs.rdi;
        const char *buf = (const char *)(uintptr_t)lm64_regs.rsi;
        uint32_t len = (uint32_t)lm64_regs.rdx;
        if (len > 4096 || !buf) { lm64_regs.rax = (uint64_t)-14; return 0; }
        if (fd == 1 || fd == 2) {
            lm64_com1_write(buf, len);
            for (uint32_t i = 0; i < len; i++) vga_putc(buf[i]);
            lm64_regs.rax = len;
        } else {
            lm64_regs.rax = (uint64_t)linux_syscall(__NR_write, a);
        }
        return 0;
    }
    case NR64_GETPID:
    case NR64_GETTID:
        lm64_regs.rax = 1;
        return 0;
    case NR64_SET_TID_ADDRESS:
        lm64_regs.rax = 1;
        return 0;
    case NR64_SET_ROBUST_LIST:
    case NR64_ARCH_PRCTL:
        lm64_regs.rax = 0;
        return 0;
    case NR64_EXIT:
    case NR64_EXIT_GROUP:
        return 1;
    default:
        break;
    }
    int mapped = x64_to_i386(nr);
    if (mapped >= 0) {
        lm64_regs.rax = (uint64_t)(int64_t)linux_syscall(mapped, a);
        return 0;
    }
    lm64_regs.rax = (uint64_t)-38;      /* -ENOSYS */
    return 0;
}

/* Hand-assembled x86-64 user program:
 *   write(1, msg, 13); exit(0);
 * Uses the Linux x86-64 syscall ABI (rax=nr, rdi/rsi/rdx=args, syscall). */
static const uint8_t user_prog[] = {
    0x48, 0xc7, 0xc0, 0x01, 0x00, 0x00, 0x00,         /* mov $1, %rax  (write) */
    0x48, 0xc7, 0xc7, 0x01, 0x00, 0x00, 0x00,         /* mov $1, %rdi  (stdout) */
    0x48, 0xc7, 0xc6, 0x00, 0x10, 0x80, 0x00,         /* mov $0x801000, %rsi */
    0x48, 0xc7, 0xc2, 0x0d, 0x00, 0x00, 0x00,         /* mov $13, %rdx */
    0x0f, 0x05,                                       /* syscall */
    0x48, 0xc7, 0xc0, 0x3c, 0x00, 0x00, 0x00,         /* mov $60, %rax (exit) */
    0x48, 0x31, 0xff,                                 /* xor %rdi, %rdi */
    0x0f, 0x05,                                       /* syscall */
    0xf4                                              /* hlt (unreachable) */
};

uint32_t lm64_setup_paging(void) {
    for (int i = 0; i < 512; i++) {
        lm64_pml4[i] = 0;
        lm64_pdpt[i] = 0;
        lm64_pd[i]   = 0;
    }
    /* PML4[0] -> PDPT, PDPT[0] -> PD, PD[0..511] = 2-MiB identity pages.
     * Flags 0x87 = P | RW | US | PS so 64-bit ring-3 can execute/read. */
    lm64_pml4[0] = (uint64_t)(uintptr_t)&lm64_pdpt[0] | 0x07ULL;
    lm64_pdpt[0] = (uint64_t)(uintptr_t)&lm64_pd[0]   | 0x07ULL;
    for (int i = 0; i < 512; i++)
        lm64_pd[i] = ((uint64_t)i << 21) | 0x87ULL;
    return (uint32_t)(uintptr_t)&lm64_pml4[0];
}

int lm64_selftest(void) {
    if (!lm_supported()) return -1;
    uint32_t pml4 = lm64_setup_paging();

    uint8_t *code = (uint8_t *)LM64_USER_CODE;
    for (uint32_t i = 0; i < sizeof(user_prog); i++) code[i] = user_prog[i];
    const char *msg = "LM64_USER_OK\n";
    uint8_t *msgp = (uint8_t *)LM64_USER_MSG;
    for (int i = 0; msg[i]; i++) msgp[i] = (uint8_t)msg[i];
    for (uint32_t i = 0; i < 64; i++) ((uint8_t *)LM64_USER_STACK)[i] = 0;

    return lm64_run(pml4, LM64_USER_CODE, LM64_USER_STACK);
}
