#ifndef PROC_H
#define PROC_H

#include <stdint.h>
#include "idt.h"

/* CatOS tasks.
 *
 * Slot 0 is the kernel shell: it runs on the boot stack in ring 0 and is
 * scheduled like any other task, so typing a command while a user program
 * spins in the background keeps the shell responsive.
 *
 * Slots 1..PROC_MAX-1 are ring-3 processes: each has its own page
 * directory, its own 8 KiB kernel stack (TSS.esp0) and a CE image mapped
 * into its private 4 MiB window.  A page fault inside user code kills only
 * that process; the shell survives and reports the exit status.
 */

#define PROC_MAX        32       /* Phase 3b: room for fork() children */
#define PROC_KSTACK     8192u
#define PROC_SLICE      3            /* PIT ticks per time slice (30 ms) */

#define PROC_FREE       0
#define PROC_READY      1
#define PROC_RUNNING    2
#define PROC_ZOMBIE     3
#define PROC_BLOCKED    4       /* waiting on a mutex/semaphore (Phase 1) */

/* Tagged exit status for a process killed by a fault/signal: the high 24
 * bits are this tag, the low byte is the signal number.  Exit codes are
 * otherwise passed through untouched (a program may legitimately return
 * 200, 350, ...), so the shell must not use a `>= 128` heuristic. */
#define PROC_EXIT_KILLED 0x4B4C0000u

void     proc_init(void);
int      proc_ready(void);
int      proc_count(void);
int      proc_current_pid(void);
uint32_t proc_ticks(void);

/* ABI mode for int 0x80 interpretation (L1). */
#define PROC_ABI_CE     0       /* cdecl stack args, CE API index */
#define PROC_ABI_LINUX  1       /* Linux i386 register args -> linux_syscall */
int      proc_abi_mode(void);

/* Load a .ce into a fresh address space and make it runnable.
 * Returns the pid (>0) or a negative error code. */
int      proc_spawn(const char *path, int argc, char **argv);
/* L2: load a static i386 ELF32 ET_EXEC with Linux ABI (register syscall). */
int      proc_spawn_elf(const char *path, int argc, char **argv);

/* Wait for `pid` to exit, reap it and return its exit code. */
int      proc_wait(int pid);

/* Non-blocking probe used by the job layer (a windowed terminal must never
 * sit inside proc_wait(): that freezes the desktop it belongs to).
 *   0 = still running, 1 = zombied (its code is written to *code if given),
 *  -1 = no such pid.  Nothing is reaped here. */
int      proc_peek(int pid, int *code);

/* Release a pid that proc_peek() reported as zombied. */
void     proc_reap_pid(int pid);

/* Terminate a process (0 = the running ring-3 process). */
int      proc_kill(int pid);

/* Print the process table. */
void     proc_list(void);

/* ---- Phase 1: kernel threads + blocking --------------------------- */

/* Create a ring-0 kernel thread.  It shares the kernel page directory and
 * is scheduled exactly like a user process; when fn() returns the thread
 * exits with code 0 and can be reaped by proc_wait().  Returns pid > 0. */
int      kthread_create(void (*fn)(void *), void *arg, const char *name);

/* Mark the running task BLOCKED and yield until proc_unblock() wakes it.
 * Only legal from task context with interrupts enabled. */
void     proc_block_current(void);
/* Yield the CPU until `n` PIT ticks have elapsed (10 ms each).  Used by
 * resident drivers that poll instead of blocking on an IRQ. */
void     proc_sleep_ticks(int n);
/* 1 while `pid` exists and has not finished (used to decide whether an
 * IRQ claim or a driver name still belongs to a live process). */
int      proc_alive(int pid);
void     proc_unblock(int pid);

/* Exit a kernel thread from ordinary C context (NOT the interrupt frame
 * path).  proc_exit_current() returns the next frame for idt.s to resume;
 * a C caller discards that return value, which desynchronises `current`
 * from the CPU and wedges the scheduler.  This variant just marks ZOMBIE
 * and halts: the next PIT tick sees state != RUNNING and switches away. */
void     kthread_exit_current(int code);

/* Wait-for-graph edge for the lockdep checker (0 = not waiting). */
void     proc_set_wait_target(int pid, int owner_pid);
int      proc_get_wait_target(int pid);

/* Phase 2: signal polling lives in ipc.c, called from the PIT tick. */
void     ipc_poll_signals(void);

/* Phase 3: 1 when a page fault at `cr2` hit the current process' stack
 * guard page (used to print a STACK OVERFLOW diagnostic in idt.c). */
int      proc_is_guard_fault(uint32_t cr2);

/* ---- Phase 3b: fork ----------------------------------------------- */
/* Fork the calling process.  Returns the child pid to the parent and 0 to
 * the child; both resume from the same instruction after the syscall.
 * `f` is the caller's interrupt frame (its eax becomes the fork result).
 * The child gets a full physical copy of the address space (no COW yet),
 * so parent and child writes are isolated. */
int      proc_fork(frame_t *f);
/* Phase 10: create a thread inside the calling process.  The new
 * execution stream shares the page directory (so it sees the same
 * globals) and gets its own stack.  Returns the new pid/tid, or <0. */
int      proc_thread_create(uint32_t entry, uint32_t arg);
int      proc_thread_count(int tgid);
/* Phase 3b-2: handle a write fault on a copy-on-write page.  Returns 1
 * when the page was copied (the caller must retry the instruction), 0
 * when this was not a COW fault (caller falls through to kill/panic). */
int      proc_handle_cow_fault(uint32_t cr2, uint32_t err);

/* ---- N3: per-process memory helpers (keyed by the memory owner = tgid) ---- */
int      proc_mem_owner(int pid);           /* tgid for threads, pid otherwise */
int      proc_map_user_page(int owner_pid, uint32_t va, int writable);
void     proc_unmap_user_range(int owner_pid, uint32_t start, uint32_t end);
void     proc_protect_user_range(int owner_pid, uint32_t start, uint32_t end,
                                 int writable);
/* N3.4: real first-fit user heap with free/recycling (replaces the bump
 * allocator for the CE alloc/free syscalls). */
void    *proc_user_alloc(uint32_t size);
void     proc_user_free(void *p);
uint32_t proc_user_heap_used(int owner_pid);
uint32_t proc_user_heap_total(int owner_pid);

/* ---- called from the interrupt/syscall front end ------------------ */
frame_t *proc_tick(frame_t *f);                       /* PIT */
frame_t *proc_exit_current(frame_t *f, int code);     /* exit() syscall */
frame_t *proc_kill_current(frame_t *f, const char *why, uint32_t detail);

#endif
