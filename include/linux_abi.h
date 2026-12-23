#ifndef LINUX_ABI_H
#define LINUX_ABI_H

#include <stdint.h>

/*
 * Linux i386 syscall numbers and errno values.  Kept in one place so the
 * S0 gateway (ce_syscall) and the L1 native int 0x80 ABI stay in sync.
 * Numbers are the classic i386 table (unchanged, stable ABI).
 */
#ifndef __NR_exit
#define __NR_exit                 1
#define __NR_fork                 2
#define __NR_read                 3
#define __NR_write                4
#define __NR_open                 5
#define __NR_close                6
#define __NR_waitpid              7
#define __NR_creat                8
#define __NR_link                 9
#define __NR_unlink              10
#define __NR_execve              11
#define __NR_chdir               12
#define __NR_time                13
#define __NR_mknod               14
#define __NR_chmod              15
#define __NR_lchown              16
#define __NR_break               17
#define __NR_oldstat             18
#define __NR_lseek              19
#define __NR_getpid              20
#define __NR_mount               21
#define __NR_umount              22
#define __NR_setuid              23
#define __NR_getuid              24
#define __NR_stime               25
#define __NR_ptrace              26
#define __NR_alarm               27
#define __NR_oldfstat            28
#define __NR_pause               29
#define __NR_utime               30
#define __NR_access              33
#define __NR_sync                36
#define __NR_kill                37
#define __NR_rename              38
#define __NR_mkdir               39
#define __NR_rmdir               40
#define __NR_dup                 41
#define __NR_pipe                42
#define __NR_times               43
#define __NR_brk                 45
#define __NR_setgid             46
#define __NR_getgid             47
#define __NR_geteuid            49
#define __NR_getegid            50
#define __NR_ioctl              54
#define __NR_fcntl              55
#define __NR_getppid            64
#define __NR_gettimeofday       78
#define __NR_munmap             91
#define __NR_mmap2             192
#define __NR_getcwd            183
#define __NR_nanosleep         162
#define __NR_sched_yield       158
#define __NR_rt_sigaction      174
#define __NR_rt_sigprocmask    175
#define __NR_rt_sigreturn      173
#define __NR_getdents64        220
#define __NR_uname             122
#define __NR_wait4             114
#define __NR_vfork             190
#define __NR_exit_group        252
#define __NR_socketcall        102
#define __NR_stat              106
#define __NR_fstat             108
#define __NR_lseek             19
#define __NR_mprotect          125
#define __NR_access            33
#define __NR_chdir             12
#define __NR_getcwd            183
#define __NR_fcntl             55
#define __NR_unlink            10
#define __NR_rename            38
#define __NR_mkdir             39
#define __NR_rmdir             40
#define __NR_dup               41
#define __NR_dup2              63
#define __NR_waitpid            7
#define __NR_clock_gettime    265
#define __NR_times             43
#endif

/* mmap(2) protection and flags (i386 Linux) */
#define LINUX_PROT_READ   0x1
#define LINUX_PROT_WRITE  0x2
#define LINUX_PROT_EXEC   0x4
#define LINUX_MAP_PRIVATE 0x02
#define LINUX_MAP_FIXED   0x10
#define LINUX_MAP_ANON    0x20

/* open(2) flags (i386 Linux) */
#define LINUX_O_ACCMODE  0x003
#define LINUX_O_RDONLY   0x000
#define LINUX_O_WRONLY   0x001
#define LINUX_O_RDWR     0x002
#define LINUX_O_CREAT    0x040
#define LINUX_O_TRUNC    0x200
#define LINUX_O_APPEND   0x400

/* Linux errno values (negative return convention). */
#define LINUX_ENOSYS   38
#define LINUX_EBADF     9
#define LINUX_EINVAL   22
#define LINUX_EFAULT   14
#define LINUX_ENOENT    2
#define LINUX_EACCES   13
#define LINUX_EPERM     1
#define LINUX_ENOMEM   12
#define LINUX_EAGAIN   11
#define LINUX_EINTR     4
#define LINUX_ENOTSUP  95
#define LINUX_EISDIR   21
#define LINUX_ESPIPE   29
#define LINUX_EIO      5
#define LINUX_EEXIST  17

/* A syscall takes six 32-bit args; Linux uses -errno on failure. */
typedef struct {
    uint32_t a[6];
} linux_args_t;

/* Core dispatcher.  nr is a Linux __NR_* number, args holds up to 6 words.
 * Returns >= 0 on success, -errno on failure.  Shared by S0 gateway and
 * the L1 native int 0x80 path. */
#include "idt.h"
int linux_syscall(int nr, uint32_t *args);
/* Gateway entry for int 0x80 in LINUX_ABI mode (handles exit/exit_group). */
frame_t *linux_syscall_gate(int nr, uint32_t *args, frame_t *f);

#endif
