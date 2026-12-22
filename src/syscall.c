/* syscall.c - int 0x80 dispatcher for the CE API table.
 *
 * Why a trampoline table instead of pointing the API slot straight at the
 * kernel functions: in ring 3 the kernel's addresses are supervisor-only,
 * so a direct call would fault.  Each entry of the stub page is
 *
 *     b8 <index>  cd 80  c3        mov eax,index; int 0x80; ret
 *
 * which costs one interrupt per call but needs no changes to .ce files
 * (the ABI is still "call through the pointer in the API slot").
 *
 * Argument addressing: the trampoline was reached by `call`, so the user
 * stack holds [return address][arg1]...[arg6].  From ring 3 the CPU also
 * pushed SS:ESP, available as f->useresp.  When a callback invoked by the
 * kernel (e.g. the `ls` callback) calls back in from ring 0, the same
 * layout sits right after the interrupt frame's EIP/CS/EFLAGS.
 */

#include "proc.h"
#include "linux_abi.h"
#include "syscall.h"
#include "ce.h"
#include "linux_abi.h"

/* S0 gateway with trap-frame access (exit/exit_group).  Defined in
 * linux_syscall.c; declared here to avoid pulling idt.h into linux_abi.h. */
frame_t *linux_syscall_gate(int nr, uint32_t *up, frame_t *f);
#include "proc.h"
#include "paging.h"
#include "mm.h"
#include "vga.h"
#include "fs.h"
#include "io.h"

extern uint32_t sys_call6(void *fn, uint32_t *args);
extern uint32_t sys_call8(void *fn, uint32_t *args);

/* per-process user heap: first-fit free-list inside the private window */
static uint32_t user_alloc(uint32_t size) {
    return (uint32_t)proc_user_alloc(size);
}

static int copy_user_string(char *dst, const char *src, int max) {
    int i = 0;
    if (!src) { dst[0] = 0; return 0; }
    while (src[i] && i < max - 1) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return i;
}

/* exec() from ring 3: spawn a child process on the same .ce and wait for
 * it.  Loading over the caller's image (what ring-0 exec does) is not an
 * option once every process owns its address space. */
static int sys_exec(const char *path, int argc, char **argv) {
    char pbuf[160];
    char abuf[1024];
    char *av[32];
    if (!path) return -1;
    copy_user_string(pbuf, path, sizeof(pbuf));
    int an = argc;
    if (an < 0) an = 0;
    if (an > 31) an = 31;
    int used = 0;
    for (int i = 0; i < an; i++) {
        const char *s = (argv && argv[i]) ? argv[i] : "";
        int n = 0;
        while (s[n] && used + n + 1 < (int)sizeof(abuf)) { abuf[used + n] = s[n]; n++; }
        abuf[used + n] = 0;
        av[i] = &abuf[used];
        used += n + 1;
    }
    av[an] = 0;
    int pid = proc_spawn(pbuf, an, av);
    if (pid < 0) return -1;
    return proc_wait(pid);
}

frame_t *syscall_dispatch(frame_t *f) {
    /* L1: Linux i386 ABI uses register arguments (ebx/ecx/edx/esi/edi/ebp)
     * and Linux syscall numbers in eax; frame_t already holds the full
     * register snapshot from the int 0x80 entry. */
    if (proc_abi_mode() == PROC_ABI_LINUX) {
        uint32_t largs[6] = { f->ebx, f->ecx, f->edx, f->esi, f->edi, f->ebp };
        return linux_syscall_gate((int)f->eax, largs, f);
    }
    uint32_t nr = f->eax;
    int count = ce_api_count();
    if ((int)nr >= count) { f->eax = (uint32_t)-1; return f; }

    /* locate the six cdecl arguments */
    uint32_t *base;
    if ((f->cs & 3) == 3) {
        base = (uint32_t *)f->useresp;                 /* [0]=ret, [1]=arg1 */
    } else {
        base = (uint32_t *)((uint8_t *)&f->eip + 12);  /* ring-0 callback */
    }
    uint32_t args[8];
    for (int i = 0; i < 8; i++) args[i] = base[1 + i];

    int idx_exit = CE_API_INDEX(exit);
    int idx_exec = CE_API_INDEX(exec);
    int idx_alloc = CE_API_INDEX(alloc);
    int idx_free = CE_API_INDEX(free);
    int idx_fork = CE_API_INDEX(fork);
    int idx_ce_syscall = CE_API_INDEX(ce_syscall);

    if ((int)nr == idx_fork) {
        /* fork cannot use the generic table dispatch: it creates a second
         * address space and frame.  The child's frame (eax=0) is installed
         * by proc_fork; the parent resumes here with eax=child pid. */
        int child = proc_fork(f);
        f->eax = (uint32_t)child;
        return f;
    }

    if ((int)nr == idx_exit) {
        return proc_exit_current(f, (int)args[0]);
    }
    if ((int)nr == idx_exec) {
        f->eax = (uint32_t)sys_exec((const char *)args[0], (int)args[1],
                                    (char **)args[2]);
        return f;
    }
    if ((int)nr == idx_alloc) {
        f->eax = user_alloc(args[0]);
        return f;
    }
    if ((int)nr == idx_free) {
        proc_user_free((void *)args[0]);
        f->eax = 0;
        return f;
    }

    if ((int)nr == idx_ce_syscall) {
        /* S0 gateway: args[0]=Linux nr, args[1]=user block pointer.  Route
         * through the gate so exit/exit_group can terminate the caller. */
        uint32_t *up = (uint32_t *)(uintptr_t)args[1];
        return linux_syscall_gate((int)args[0], up, f);
    }

    void *fn = ce_api_fn((int)nr);
    if (!fn) { f->eax = (uint32_t)-1; return f; }

    f->eax = sys_call8(fn, args);
    return f;
}
