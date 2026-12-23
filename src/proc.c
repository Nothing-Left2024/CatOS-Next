/* proc.c - ring-3 processes and the round-robin scheduler.
 *
 * Each process owns:
 *   - a page directory (kernel mappings shared, USER_BASE window private),
 *   - a kernel stack used by TSS.esp0 for syscalls and interrupts,
 *   - a saved interrupt frame that doubles as the task's context.
 *
 * Switching tasks is therefore just "return another frame from the
 * interrupt dispatcher": idt.s reloads ESP from it and irets.  A brand new
 * process starts from a hand-built frame that irets into ring 3.
 */

#include "proc.h"
#include "ce.h"
#include "fs.h"
#include "fat.h"
#include "mm.h"
#include "paging.h"
#include "driver.h"
#include "gdt.h"
#include "vga.h"
#include "io.h"
#include "klog.h"
#include "vma.h"

/* PROC_EXIT_KILLED lives in proc.h so the shell can decode it. */

typedef struct {
    int      pid;
    int      state;
    int      exit_code;
    int      parent;
    char     name[20];
    uint32_t pd;                 /* page directory physical address */
    uint32_t esp;                /* saved kernel ESP (interrupt frame) */
    uint32_t kstack_top;         /* TSS.esp0 while this task runs */
    int      npages;             /* owned user pages (statistics only) */
    uint32_t user_entry;
    uint32_t user_esp;
    int      is_thread;          /* Phase 1: ring-0 kernel thread */
    int      user_thread;        /* Phase 10: ring-3 thread sharing tgid */
    int      tgid;               /* thread group leader pid (0 = process) */
    int      wait_target;        /* lockdep: pid whose lock we wait on */
    uint32_t wake_tick;          /* timed sleep wake-up tick (0 = none) */
    int      wait_pid;           /* proc_wait target pid (0 = none) */
    int      abi_mode;           /* L1: PROC_ABI_CE or PROC_ABI_LINUX */
} proc_t;

static proc_t   procs[PROC_MAX];
static uint8_t  kstacks[PROC_MAX][PROC_KSTACK] __attribute__((aligned(16)));
static int      current;
static int      slice;
static volatile uint32_t ticks;
static int      started;

int proc_abi_mode(void) { return procs[current].abi_mode; }

/* ---- N3.4: per-process user heap free list ---------------------------
 * Offsets are relative to uheap_base[owner].  The array is sorted by offset
 * and coalesces adjacent free blocks.  Threads resolve to the leader's
 * table through proc_mem_owner(). */
#define UBLK_MAX 256
typedef struct {
    uint32_t off;
    uint32_t size;
    uint8_t  used;
} ublk_t;

static ublk_t   uheap[PROC_MAX][UBLK_MAX];
static int      uheap_n[PROC_MAX];
static uint32_t uheap_base[PROC_MAX];
static uint32_t uheap_limit[PROC_MAX];
static uint32_t uheap_mapped[PROC_MAX];

/* Kernel-thread entry points.  Kept in a side table so the trampoline can
 * stay a plain C function (arguments arrive via the saved frame, not via
 * the cdecl stack). */
static void (*kth_fn[PROC_MAX])(void *);
static void *kth_arg[PROC_MAX];

/* ------------------------------------------------------------------ */
/* helpers                                                            */
/* ------------------------------------------------------------------ */

static void mem_copy(void *d, const void *s, uint32_t n) {
    uint8_t *dp = (uint8_t *)d; const uint8_t *sp = (const uint8_t *)s;
    while (n--) *dp++ = *sp++;
}
static void mem_zero(void *d, uint32_t n) {
    uint8_t *p = (uint8_t *)d; while (n--) *p++ = 0;
}
static int str_len(const char *s) { int n = 0; while (s && s[n]) n++; return n; }

/* serial diagnostics: the VGA console may be mid-redraw when a process
 * dies, COM1 always has the full story */
static void dbg(const char *s) {
    while (*s) {
        while (!(inb(0x3F8 + 5) & 0x20)) { }
        outb(0x3F8, (uint8_t)*s++);
    }
}
static void dbg_hex(uint32_t v) {
    static const char *h = "0123456789abcdef";
    char b[11]; b[0] = '0'; b[1] = 'x';
    for (int i = 0; i < 8; i++) b[2 + i] = h[(v >> (28 - i * 4)) & 0xF];
    b[10] = 0;
    dbg(b);
}
static void dbg_dec(uint32_t v) {
    char b[12]; int n = 0;
    if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
    char o[12]; int k = 0;
    while (n) o[k++] = b[--n];
    o[k] = 0;
    dbg(o);
}

static uint32_t virt_to_phys(uint32_t pd, uint32_t vaddr) {
    uint32_t *pdt = (uint32_t *)pd;
    uint32_t pde = pdt[vaddr >> 22];
    if (!(pde & PAGE_PRESENT)) return 0;
    uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
    uint32_t pte = pt[(vaddr >> 12) & 0x3FF];
    if (!(pte & PAGE_PRESENT)) return 0;
    return pte & 0xFFFFF000u;
}

/* write into a process' address space from ring 0 */
static int user_write(uint32_t pd, uint32_t vaddr, const void *src, uint32_t len) {
    const uint8_t *s = (const uint8_t *)src;
    while (len) {
        uint32_t phys = virt_to_phys(pd, vaddr);
        if (!phys) return -1;
        uint32_t off = vaddr & 0xFFF;
        uint32_t n = MM_PAGE_SIZE - off;
        if (n > len) n = len;
        mem_copy((uint8_t *)phys + off, s, n);
        s += n; vaddr += n; len -= n;
    }
    return 0;
}

/* Phase 3b-2: reference count for user pages that may be shared by COW.
 * A page is freed only when the last mapping drops it. */
static uint8_t page_ref[MM_MAX_PAGES];

static void page_get(uint32_t phys) {
    uint32_t i = phys >> MM_PAGE_SHIFT;
    if (i < MM_MAX_PAGES && page_ref[i] < 255) page_ref[i]++;
}

static void page_put(uint32_t phys) {
    uint32_t i = phys >> MM_PAGE_SHIFT;
    if (i >= MM_MAX_PAGES) return;
    if (page_ref[i] > 0) page_ref[i]--;
    if (page_ref[i] == 0) pfa_free((void *)phys);
}

static int alloc_user_page(proc_t *p, uint32_t vaddr, uint32_t flags) {
    void *pg = pfa_alloc0();
    if (!pg) return -1;
    if (paging_map(p->pd, vaddr, (uint32_t)pg, flags | PAGE_USER | PAGE_OWNED) != 0) {
        pfa_free(pg);
        return -1;
    }
    page_ref[((uint32_t)pg) >> MM_PAGE_SHIFT] = 1;
    p->npages++;
    return 0;
}

/* Walk every private user page table and release the frames this process
 * owns.  PTEs without PAGE_OWNED are MMIO/DMA scratch mappings that must
 * never be handed to page_put(). */
static void free_user_pages(proc_t *p) {
    if (!p->pd) return;
    uint32_t *pd = (uint32_t *)p->pd;
    for (uint32_t idx = 0; idx < 1024; idx++) {
        uint32_t pde = pd[idx];
        if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) continue;
        uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
        for (uint32_t i = 0; i < 1024; i++) {
            uint32_t pte = pt[i];
            if ((pte & PAGE_PRESENT) && (pte & PAGE_OWNED))
                page_put(pte & 0xFFFFF000u);
        }
    }
}

/* The API slot the kernel writes into a CE image must point at an ARRAY OF
 * FUNCTION POINTERS (that is how ce_abi.h uses it: `api->write(...)` is
 * `call *(%eax)`).  So the stub page holds:
 *
 *   0x000..0x2FF  pointer table: entry i -> 0x400 + i*8
 *   0x400..       code: mov eax,i; int 0x80; ret
 *   0xF00         exit(0) trampoline (fake return address of ce_main)
 */
#define STUB_CODE_OFF 0x400

/* Fill EVERY slot of the pointer table.  A .ce built against a newer API
 * header may call an index this kernel does not implement; in the old
 * code those slots were left zero (or contained stale frame contents),
 * so the call jumped to a bogus address and died with a #GP(0) that
 * pointed at an unrelated instruction.  Unimplemented slots now execute
 * `mov eax,-1; ret` -> the API simply returns -1 (ENOSYS). */
static void build_stub_page(uint8_t *page) {
    int n = ce_api_count();
    if (n > 256) n = 256;
    uint32_t *vec = (uint32_t *)page;
    for (int i = 0; i < 256; i++) {
        uint8_t *p = page + STUB_CODE_OFF + (uint32_t)i * 8;
        vec[i] = USER_STUB + STUB_CODE_OFF + (uint32_t)i * 8;
        if (i < n) {
            p[0] = 0xB8;                        /* mov eax, imm32 */
            p[1] = (uint8_t)(i & 0xFF);
            p[2] = (uint8_t)((i >> 8) & 0xFF);
            p[3] = 0; p[4] = 0;
            p[5] = 0xCD; p[6] = 0x80;           /* int 0x80 */
            p[7] = 0xC3;                        /* ret */
        } else {
            p[0] = 0xB8;                        /* mov eax, -1 */
            p[1] = 0xFF; p[2] = 0xFF; p[3] = 0xFF; p[4] = 0xFF;
            p[5] = 0xC3;                        /* ret */
            p[6] = 0x90; p[7] = 0x90;           /* nop */
        }
    }
    uint8_t *e = page + 0xF00;
    int ex = CE_API_INDEX(exit);
    /* ce_main() returns with its result in EAX.  This trampoline is the
     * return address pushed onto the user stack, so push EAX twice: once as
     * the int 0x80 return slot and once as the exit code.  Zeroing EAX here
     * (the old code) silently turned every `return n;` into exit status 0,
     * while api->exit(n) worked -- exactly why add.ce reported 0. */
    e[0] = 0x50;                                /* push eax: int return slot */
    e[1] = 0x50;                                /* push eax: exit code */
    e[2] = 0xB8;                                /* mov eax, exit */
    e[3] = (uint8_t)(ex & 0xFF);
    e[4] = (uint8_t)((ex >> 8) & 0xFF);
    e[5] = 0; e[6] = 0;
    e[7] = 0xCD; e[8] = 0x80;                   /* int 0x80 */
    e[9] = 0xEB; e[10] = 0xFE;                  /* jmp $ */
}

/* ------------------------------------------------------------------ */
/* scheduler                                                          */
/* ------------------------------------------------------------------ */

static int pick_next(void) {
    for (int i = 1; i <= PROC_MAX; i++) {
        int n = (current + i) % PROC_MAX;
        if (procs[n].state == PROC_READY) return n;
    }
    return -1;
}

static void switch_to(int n) {
    if (n == current) {
        procs[n].state = PROC_RUNNING;
        return;
    }
    if (procs[current].state == PROC_RUNNING) procs[current].state = PROC_READY;
    procs[n].state = PROC_RUNNING;
    current = n;
    gdt_set_kernel_stack(procs[n].kstack_top);
    /* kernel threads share the boot page directory */
    paging_switch(procs[n].pd ? procs[n].pd : paging_kernel_pd());
}

frame_t *proc_tick(frame_t *f) {
    ticks++;
    /* Always save the interrupted context: a task may block mid-slice and
     * must still resume from the exact instruction after proc_block(). */
    procs[current].esp = (uint32_t)f;

    /* N3/threads: wake timed sleepers before choosing the next task. */
    for (int i = 0; i < PROC_MAX; i++) {
        proc_t *p = &procs[i];
        if (p->state == PROC_BLOCKED && p->wake_tick &&
            (int32_t)(ticks - p->wake_tick) >= 0) {
            p->wake_tick = 0;
            p->state = PROC_READY;
        }
    }
    ipc_poll_signals();           /* Phase 2: deliver pending signals */

    int must_yield = (procs[current].state != PROC_RUNNING);
    if (!must_yield && ++slice < PROC_SLICE) return f;
    slice = 0;

    int n = pick_next();
    if (n < 0) {
        /* No other task is READY.  A timed sleeper stays BLOCKED until its
         * wake tick (the hlt loop around proc_tick keeps ticking); any
         * other blocked task is resumed rather than hanging the machine. */
        if (must_yield) {
            if (procs[current].state == PROC_BLOCKED &&
                procs[current].wake_tick)
                return f;
            procs[current].state = PROC_RUNNING;
        }
        return f;
    }
    if (n == current) {
        procs[current].state = PROC_RUNNING;
        procs[current].wake_tick = 0;
        return f;
    }

    switch_to(n);
    return (frame_t *)procs[n].esp;
}

/* Wake every task blocked in proc_wait() for `pid`. */
static void proc_wake_waiters(int pid) {
    for (int i = 1; i < PROC_MAX; i++) {
        if (procs[i].state == PROC_BLOCKED && procs[i].wait_pid == pid) {
            procs[i].wait_pid = 0;
            procs[i].state = PROC_READY;
        }
    }
}

/* When a group leader exits/killed, remaining user threads cannot keep
 * running on a torn-down address space; retire them as zombies too. */
static void proc_kill_threads_of(int leader, int code) {
    for (int i = 1; i < PROC_MAX; i++) {
        if (i == leader) continue;
        if (procs[i].user_thread && procs[i].tgid == leader &&
            procs[i].state != PROC_FREE && procs[i].state != PROC_ZOMBIE) {
            procs[i].state = PROC_ZOMBIE;
            procs[i].exit_code = code;
            proc_wake_waiters(i);
        }
    }
}

static void proc_reap(int slot) {
    proc_t *p = &procs[slot];
    /* A ring-3 thread shares the group leader's address space and page
     * directory; only the leader frees frames, page tables and VMAs. */
    int shared_space = p->user_thread;
    if (!shared_space) {
        free_user_pages(p);
        vma_reset(slot);
        uheap_n[slot] = 0;
    }
    driver_unregister_pid(slot);   /* revoke any port grant it held */
    driver_irq_drop_pid(slot);     /* and any IRQ claim */
    p->npages = 0;
    if (p->pd && !p->is_thread && !shared_space) paging_free_pd(p->pd);
    p->pd = 0;
    p->state = PROC_FREE;
    p->esp = 0;
    p->kstack_top = 0;
    p->pid = 0;
    p->is_thread = 0;
    p->user_thread = 0;
    p->tgid = 0;
    p->wait_target = 0;
    p->wake_tick = 0;
    p->wait_pid = 0;
    kth_fn[slot] = 0;
    kth_arg[slot] = 0;
}

/* build the frame a fresh ring-3 task starts from */
static void build_user_frame(proc_t *p, uint32_t entry, uint32_t user_esp) {
    uint32_t *sp = (uint32_t *)((uint8_t *)kstacks[p->pid] + PROC_KSTACK);
    *--sp = USER_DS;                 /* ss */
    *--sp = user_esp;                /* esp */
    *--sp = 0x00000202u;             /* eflags: IF=1, reserved bit 1 */
    *--sp = USER_CS;                 /* cs */
    *--sp = entry;                   /* eip */
    *--sp = 0;                       /* err */
    *--sp = 0;                       /* vector */
    *--sp = 0;                       /* eax */
    *--sp = 0;                       /* ecx */
    *--sp = 0;                       /* edx */
    *--sp = 0;                       /* ebx */
    *--sp = 0;                       /* esp_org */
    *--sp = 0;                       /* ebp */
    *--sp = 0;                       /* esi */
    *--sp = 0;                       /* edi */
    *--sp = USER_DS;                 /* ds */
    *--sp = USER_DS;                 /* es */
    p->esp = (uint32_t)sp;
    p->kstack_top = (uint32_t)kstacks[p->pid] + PROC_KSTACK;
}

/* ------------------------------------------------------------------ */
/* Phase 1: kernel threads and blocking                               */
/* ------------------------------------------------------------------ */

static int free_slot(void);          /* defined in the spawning section */

void kthread_exit_current(int code) {
    procs[current].state = PROC_ZOMBIE;
    procs[current].exit_code = code;
    proc_wake_waiters(procs[current].pid);
    /* The next PIT tick sees state != RUNNING, saves this frame and picks
     * another READY task.  We cannot use proc_exit_current() here: that
     * function returns the next frame for idt.s, but a C caller discards
     * the return value, leaving `current` out of sync with the CPU. */
    __asm__ volatile ("sti; hlt; cli");
    for (;;) __asm__ volatile ("hlt");
}

static void kthread_trampoline(void) {
    int pid = proc_current_pid();
    void (*fn)(void *) = kth_fn[pid];
    void *arg = kth_arg[pid];
    if (fn) fn(arg);
    kthread_exit_current(0);
}

int kthread_create(void (*fn)(void *), void *arg, const char *name) {
    if (!fn || !started) return -1;
    int slot = free_slot();
    if (slot < 0) return -2;

    proc_t *p = &procs[slot];
    mem_zero(p, sizeof(*p));
    p->pid = slot;
    p->state = PROC_RUNNING;   /* not READY until the frame is complete */
    p->parent = current;
    p->is_thread = 1;          /* shares the kernel PD, never frees it */
    p->pd = 0;
    p->kstack_top = (uint32_t)kstacks[slot] + PROC_KSTACK;
    {
        int i = 0;
        if (name) while (name[i] && i < (int)sizeof(p->name) - 1) {
            p->name[i] = name[i]; i++;
        }
        p->name[i] = 0;
    }

    /* A ring-0 frame has the same 17-dword layout as a user frame; the
     * useresp/ss slots are unused placeholders for iret. */
    uint32_t *sp = (uint32_t *)p->kstack_top;
    *--sp = KERNEL_DS;                       /* ss  (placeholder) */
    *--sp = 0;                               /* useresp (placeholder) */
    *--sp = 0x00000202u;                     /* eflags: IF=1 */
    *--sp = KERNEL_CS;                       /* cs */
    *--sp = (uint32_t)kthread_trampoline;    /* eip */
    *--sp = 0; *--sp = 0;                    /* err, vector */
    *--sp = 0; *--sp = 0; *--sp = 0; *--sp = 0;  /* eax ecx edx ebx */
    *--sp = 0; *--sp = 0; *--sp = 0;         /* esp_org ebp esi */
    *--sp = 0;                               /* edi */
    *--sp = KERNEL_DS; *--sp = KERNEL_DS;    /* ds, es */
    p->esp = (uint32_t)sp;

    kth_fn[slot] = fn;
    kth_arg[slot] = arg;
    p->state = PROC_READY;
    dbg("[kt] created pid="); dbg_dec((uint32_t)slot); dbg("\n");
    return slot;
}

/* ------------------------------------------------------------------ */
/* Phase 3b: fork                                                     */
/* ------------------------------------------------------------------ */

int proc_fork(frame_t *f) {
    if (!started) return -1;
    int slot = free_slot();
    if (slot < 0) return -2;

    proc_t *parent = &procs[current];
    proc_t *child = &procs[slot];

    /* Snapshot the parent descriptor, then give the child fresh identity.
     * PROC_MAX grew to 32 so fork children have slots to land in.  Use the
     * byte-loop copier rather than a struct assignment: a 4 KiB proc_t
     * assignment makes MinGW emit memcpy() + __chkstk_ms(), which do not
     * exist in this freestanding kernel. */
    mem_copy(child, parent, sizeof(proc_t));
    child->pid = slot;
    child->state = PROC_RUNNING;      /* not READY until the frame is built */
    child->parent = current;
    child->npages = 0;
    child->wait_target = 0;
    child->user_thread = 0;          /* fork from a thread creates a process */
    child->tgid = 0;
    child->is_thread = 0;
    child->wake_tick = 0;
    child->wait_pid = 0;

    uint32_t pt = 0;
    child->pd = paging_new_pd(&pt);
    if (!child->pd) { child->state = PROC_FREE; return -3; }

    /* N3.1: fork now walks all user-window PDEs (256 max, only the ones
     * actually allocated), sharing every owned frame read-only + COW. */
    int ppid = proc_mem_owner(current);
    proc_t *powner = &procs[ppid];
    if (!powner->pd) { proc_reap(slot); return -4; }
    {
        uint32_t *ppd = (uint32_t *)powner->pd;
        for (uint32_t pde_i = 0; pde_i < 1024; pde_i++) {
            uint32_t pde = ppd[pde_i];
            if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) continue;
            uint32_t *ppt = (uint32_t *)(pde & 0xFFFFF000u);
            uint32_t va_base = pde_i << 22;
            for (uint32_t i = 0; i < 1024; i++) {
                uint32_t pte = ppt[i];
                if (!(pte & PAGE_PRESENT)) continue;
                uint32_t phys = pte & 0xFFFFF000u;
                uint32_t va = va_base + i * MM_PAGE_SIZE;
                if (!(pte & PAGE_OWNED)) {
                    /* MMIO / DMA scratch: mirror the mapping verbatim */
                    if (paging_map(child->pd, va, phys, pte & 0xFFFu) != 0) {
                        proc_reap(slot);
                        return -6;
                    }
                    continue;
                }
                uint32_t flags = (pte & 0xFFFu) | PAGE_COW;
                flags &= ~PAGE_RW;              /* read-only until copied */
                if (paging_map(child->pd, va, phys, flags) != 0) {
                    proc_reap(slot);
                    return -6;
                }
                ppt[i] = phys | flags;          /* parent loses write too */
                __asm__ volatile ("invlpg (%0)" :: "r"(va) : "memory");
                page_get(phys);
            }
        }
    }

    /* Copy the anonymous VMA list and user heap metadata: pages are shared
     * COW so both sides see the same heap bytes until one writes. */
    vma_fork(ppid, slot);
    uheap_n[slot]      = uheap_n[ppid];
    uheap_base[slot]   = uheap_base[ppid];
    uheap_limit[slot]  = uheap_limit[ppid];
    uheap_mapped[slot] = uheap_mapped[ppid];
    for (int i = 0; i < UBLK_MAX; i++) uheap[slot][i] = uheap[ppid][i];

    /* The child needs its own kernel stack holding a copy of the syscall
     * frame.  eax=0 is the fork() result that resumes in the child. */
    child->kstack_top = (uint32_t)kstacks[slot] + PROC_KSTACK;
    uint32_t frame_sz = (sizeof(frame_t) + 15u) & ~15u;
    frame_t *cf = (frame_t *)(child->kstack_top - frame_sz);
    *cf = *f;
    cf->eax = 0;
    child->esp = (uint32_t)cf;

    child->state = PROC_READY;
    dbg("[fork] parent="); dbg_dec((uint32_t)current);
    dbg(" child="); dbg_dec((uint32_t)slot); dbg("\n");
    klog_add("FORK", child->name);
    return slot;
}

/* Phase 3b-2: copy-on-write write fault.  Called from the #PF path with
 * CR2 and the error code; returns 1 when the instruction should be retried. */
int proc_handle_cow_fault(uint32_t cr2, uint32_t err) {
    if (current <= 0) return 0;
    if (!(err & 2)) return 0;                    /* not a write fault */
    if (cr2 < USER_BASE || cr2 >= USER_LIMIT) return 0;

    proc_t *p = &procs[current];
    if (!p->pd) return 0;
    uint32_t *pd = (uint32_t *)p->pd;
    uint32_t pde = pd[USER_BASE >> 22];
    if (!(pde & PAGE_PRESENT)) return 0;
    uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
    uint32_t idx = (cr2 >> 12) & 0x3FFu;
    uint32_t pte = pt[idx];
    if (!(pte & PAGE_PRESENT) || !(pte & PAGE_COW)) return 0;

    uint32_t old = pte & 0xFFFFF000u;
    void *np = pfa_alloc0();
    if (!np) return 0;                           /* let the fault path kill it */
    mem_copy(np, (void *)old, MM_PAGE_SIZE);

    uint32_t flags = (pte & 0xFFFu) | PAGE_RW;
    flags &= ~PAGE_COW;
    pt[idx] = ((uint32_t)np & 0xFFFFF000u) | flags;
    page_ref[((uint32_t)np) >> MM_PAGE_SHIFT] = 1;
    p->npages++;

    page_put(old);                               /* drop this side's share */
    __asm__ volatile ("invlpg (%0)" :: "r"(cr2) : "memory");
    return 1;
}

/* Phase 10: user thread creation.
 *
 * A thread is a second execution stream over the SAME address space.  It
 * therefore shares the leader's page directory (nothing is copied) and only
 * needs its own stack plus an initial interrupt frame.  Pages it touches are
 * attributed to the leader, so thread exit frees nothing and the process
 * keeps working.
 *
 * Stack placement: the region between USER_STACK_TOP (0x2388000) and the
 * stub page (0x23FF000) is unused slack; slot N reserves 16 KiB just below
 * the stub.  Reusing a slot reuses the same slice, and an already-present
 * page is left alone so a second thread does not double-allocate it.
 */
int proc_thread_create(uint32_t entry, uint32_t arg) {
    if (!started || current <= 0) return -1;
    proc_t *parent = &procs[current];
    if (parent->state != PROC_RUNNING) return -1;
    if (!entry) return -1;

    int tgid = parent->user_thread ? parent->tgid : current;
    proc_t *owner = &procs[tgid];
    if (owner->state == PROC_FREE || owner->state == PROC_ZOMBIE) return -1;

    int slot = free_slot();
    if (slot < 0) return -2;
    if (slot > USER_MAX_THREAD_SLOT) return -3;

    proc_t *child = &procs[slot];
    mem_copy(child, parent, sizeof(proc_t));
    child->pid = slot;
    child->state = PROC_READY;
    child->exit_code = 0;
    child->parent = tgid;
    child->user_thread = 1;
    child->tgid = tgid;
    child->npages = 0;                 /* the leader owns every page */
    child->wait_target = 0;
    child->wake_tick = 0;
    child->wait_pid = 0;
    child->esp = 0;
    /* child->pd stays: the SAME page directory, deliberately */
    child->kstack_top = (uint32_t)(kstacks[slot] + PROC_KSTACK);

    uint32_t top = USER_THREAD_STACK_TOP -
                   (uint32_t)slot * USER_THREAD_STACK_SIZE;
    uint32_t base = top - USER_THREAD_STACK_SIZE;
    for (uint32_t va = base; va < top; va += MM_PAGE_SIZE) {
        if (virt_to_phys(owner->pd, va) != 0) continue;   /* slot reused */
        if (alloc_user_page(owner, va, PAGE_RW | PAGE_USER) != 0) {
            proc_reap(slot);
            return -4;
        }
    }

    /* [esp] = the stub that calls exit(), [esp+4] = the thread argument,
     * which is exactly what a cdecl `void f(void *arg)` expects.
     *
     * Leave 64 bytes of headroom below the stack top: syscall_dispatch()
     * always lifts EIGHT cdecl arguments off the caller's stack, so an esp
     * sitting right at `top` makes it read 0x23F7000 -- one byte past the
     * mapped slice -- and the resulting ring-0 #PF killed the process.
     * (Observed as cr2 == slot_top exactly.) */
    uint32_t esp = top - 64;
    esp -= 4;
    if (user_write(owner->pd, esp, &arg, 4) != 0) { proc_reap(slot); return -5; }
    {
        uint32_t ret = USER_EXIT_STUB;
        esp -= 4;
        if (user_write(owner->pd, esp, &ret, 4) != 0) { proc_reap(slot); return -5; }
    }
    child->user_esp = esp;
    child->user_entry = entry;
    build_user_frame(child, entry, esp);
    klog_add("THR", child->name);
    return slot;
}

int proc_thread_count(int tgid) {
    int n = 0;
    for (int i = 1; i < PROC_MAX; i++) {
        if (procs[i].state == PROC_FREE) continue;
        if (procs[i].user_thread && procs[i].tgid == tgid) n++;
    }
    return n;
}

int proc_alive(int pid) {
    if (pid <= 0 || pid >= PROC_MAX) return 0;
    int st = procs[pid].state;
    return st != PROC_FREE && st != PROC_ZOMBIE;
}

void proc_sleep_ticks(int n) {
    if (n <= 0) return;
    int me = current;
    if (me <= 0) {
        /* kernel shell: no other context to switch to, just park on ticks */
        uint32_t until = ticks + (uint32_t)n;
        while ((int32_t)(ticks - until) < 0)
            __asm__ volatile ("sti; hlt; cli");
        return;
    }
    uint32_t until = ticks + (uint32_t)n;
    procs[me].wake_tick = until;
    procs[me].state = PROC_BLOCKED;
    for (;;) {
        if (procs[me].state == PROC_RUNNING && procs[me].wake_tick == 0) break;
        if (procs[me].state == PROC_RUNNING &&
            (int32_t)(ticks - until) >= 0) {
            procs[me].wake_tick = 0;
            break;
        }
        __asm__ volatile ("sti; hlt; cli");
    }
    procs[me].wake_tick = 0;
    procs[me].state = PROC_RUNNING;
}

void proc_block_current(void) {
    int me = current;
    procs[me].state = PROC_BLOCKED;
    /* The timer tick sees BLOCKED and switches away.  When another task
     * calls proc_unblock() we become READY, get picked by pick_next() and
     * resume right after this hlt. */
    while (procs[me].state != PROC_RUNNING)
        __asm__ volatile ("sti; hlt; cli");
}

void proc_unblock(int pid) {
    if (pid <= 0 || pid >= PROC_MAX) return;
    if (procs[pid].state == PROC_BLOCKED) procs[pid].state = PROC_READY;
}

void proc_set_wait_target(int pid, int owner_pid) {
    if (pid >= 0 && pid < PROC_MAX) procs[pid].wait_target = owner_pid;
}

int proc_get_wait_target(int pid) {
    if (pid >= 0 && pid < PROC_MAX) return procs[pid].wait_target;
    return 0;
}

int proc_is_guard_fault(uint32_t cr2) {
    if (current <= 0) return 0;
    /* A single guard page can be stepped over by one large stack frame:
     * the touching address (often the far end of a local array) lands a
     * little below the guard page.  Widen the diagnostic window by a page;
     * this high unmapped band is only ever reached by a downward-growing
     * stack.  Wild pointers (e.g. 0x40000000) are far above USER_LIMIT and
     * are never mistaken for overflow. */
    return (cr2 >= USER_GUARD_PAGE - MM_PAGE_SIZE && cr2 < USER_STACK_TOP);
}

frame_t *proc_exit_current(frame_t *f, int code) {
    (void)f;
    if (current > 0 && !procs[current].user_thread)
        proc_kill_threads_of(procs[current].pid, code);
    procs[current].state = PROC_ZOMBIE;
    procs[current].exit_code = code;
    proc_wake_waiters(procs[current].pid);

    int n = pick_next();
    if (n < 0) {
        /* the kernel shell is the last task standing: it is always READY
         * while a user process runs, so this only happens if the shell
         * itself exited -- park on the idle task */
        n = 0;
        procs[0].state = PROC_RUNNING;
        current = 0;
        gdt_set_kernel_stack(procs[0].kstack_top);
        paging_switch(procs[0].pd);
        return (frame_t *)procs[0].esp;
    }
    switch_to(n);
    return (frame_t *)procs[n].esp;
}

frame_t *proc_kill_current(frame_t *f, const char *why, uint32_t detail) {
    int pid = procs[current].pid;
    uint32_t cr2;
    __asm__ volatile ("mov %%cr2, %0" : "=r"(cr2));
    klog_add("FAULT", why ? why : "kill");
    dbg("[kill] pid="); dbg_dec((uint32_t)pid);
    dbg(" vec="); dbg_dec(f->vector);
    dbg(" err="); dbg_hex(detail);
    dbg(" eip="); dbg_hex(f->eip);
    dbg(" cr2="); dbg_hex(cr2);
    dbg(" cs="); dbg_hex(f->cs);
    dbg("\n");
    vga_set_fg(VGA_LIGHT_RED);
    vga_write("\n[pid ");
    if (pid >= 10) vga_putc((char)('0' + pid / 10));
    vga_putc((char)('0' + pid % 10));
    vga_write(" ");
    vga_write(procs[current].name);
    vga_write("] killed: ");
    vga_write(why);
    vga_write(" err=0x");
    {
        static const char *hex = "0123456789abcdef";
        for (int i = 28; i >= 0; i -= 4) vga_putc(hex[(detail >> i) & 0xF]);
    }
    vga_write(" at ");
    if ((f->cs & 3) == 3) {
        /* faulting inside user code: a kernel symbol would be meaningless */
        static const char *hex = "0123456789abcdef";
        vga_write("0x");
        for (int i = 28; i >= 0; i -= 4) vga_putc(hex[(f->eip >> i) & 0xF]);
        vga_write(" (user)");
    } else {
        extern void ksym_print(uint32_t);
        ksym_print(f->eip);              /* kernel address: symbolize */
    }
    vga_write("\n");
    vga_set_fg(VGA_WHITE);
    return proc_exit_current(f, (int)(PROC_EXIT_KILLED | 11));  /* SIGSEGV */
}

/* ------------------------------------------------------------------ */
/* spawning                                                           */
/* ------------------------------------------------------------------ */

static int free_slot(void) {
    for (int i = 1; i < PROC_MAX; i++)
        if (procs[i].state == PROC_FREE) return i;
    return -1;
}

int proc_spawn(const char *path, int argc, char **argv) {
    if (!started) return -1;
    int slot = free_slot();
    if (slot < 0) return -2;

    uint32_t clus = 0, size = 0;
    if (!path || fs_resolve_file(path, &clus, &size) != 0) return -3;
    if (size < sizeof(ce_header_t) || size > CE_MAX_IMAGE + sizeof(ce_header_t))
        return -4;
    uint8_t *tmp = (uint8_t *)kmalloc(size + 8);   /* fat_read_file writes a NUL */
    if (!tmp) return -5;
    if (fat_read_file(clus, size, (char *)tmp) != 0) { kfree(tmp); return -6; }

    ce_header_t *h = (ce_header_t *)tmp;
    if (h->magic[0] != CE_MAGIC0 || h->magic[1] != CE_MAGIC1 ||
        h->magic[2] != CE_MAGIC2 || h->magic[3] != CE_MAGIC3) {
        kfree(tmp); return -7;
    }
    uint32_t img = h->image_size, bss = h->bss_size, api_off = h->api_offset;
    if ((h->entry & 0x00FFFFFFu) != 0)     { kfree(tmp); return -8; }  /* entry must be 0 */
    /* high byte of `entry` carries the program kind (GUI/console) */
    if (img > CE_MAX_IMAGE || bss > CE_MAX_BSS) { kfree(tmp); return -9; }
    if (img + sizeof(ce_header_t) > size)  { kfree(tmp); return -10; }
    if (api_off >= img || api_off + 4 > img) { kfree(tmp); return -11; }

    proc_t *p = &procs[slot];
    mem_zero(p, sizeof(*p));
    p->pid = slot;
    /* NOT ready yet: the scheduler must not pick this task until its frame
     * is built.  spawn() does disk I/O, so the PIT *will* fire in between;
     * publishing READY here would switch to an esp of 0 and triple-fault. */
    p->state = PROC_RUNNING;
    p->parent = current;
    {
        const char *base = path;
        for (const char *q = path; *q; q++) if (*q == '/') base = q + 1;
        int i = 0;
        while (base[i] && i < (int)sizeof(p->name) - 1) { p->name[i] = base[i]; i++; }
        p->name[i] = 0;
    }

    uint32_t pt = 0;
    p->pd = paging_new_pd(&pt);
    if (!p->pd) { kfree(tmp); p->state = PROC_FREE; return -12; }
    p->kstack_top = (uint32_t)kstacks[slot] + PROC_KSTACK;

    /* image + bss */
    uint32_t total = img + bss;
    uint32_t npages = (total + MM_PAGE_SIZE - 1) / MM_PAGE_SIZE;
    if (npages == 0) npages = 1;
    for (uint32_t i = 0; i < npages; i++) {
        uint32_t va = USER_BASE + i * MM_PAGE_SIZE;
        if (alloc_user_page(p, va, PAGE_RW | PAGE_USER) != 0) goto fail;
        uint32_t phys = virt_to_phys(p->pd, va);
        uint32_t off = i * MM_PAGE_SIZE;
        uint32_t n = MM_PAGE_SIZE;
        if (n > total - off) n = total - off;
        if (off < img) {
            uint32_t n2 = n;
            if (n2 > img - off) n2 = img - off;
            mem_copy((uint8_t *)phys, tmp + sizeof(ce_header_t) + off, n2);
        }
    }

    /* syscall trampolines */
    if (alloc_user_page(p, USER_STUB, PAGE_RW | PAGE_USER) != 0) goto fail;
    build_stub_page((uint8_t *)virt_to_phys(p->pd, USER_STUB));

    /* N3.4: user heap lives between the image and the stack guard page.
     * A real first-fit free list (uheap[]) replaces the old bump pointer,
     * so CE alloc/free can recycle memory. */
    uint32_t heap_base = USER_BASE + npages * MM_PAGE_SIZE;
    uint32_t heap_lim  = USER_GUARD_PAGE & ~(MM_PAGE_SIZE - 1u);
    uheap_base[slot]   = heap_base;
    uheap_limit[slot]  = heap_lim;
    uheap_mapped[slot] = heap_base;        /* pages are mapped on demand */
    uheap_n[slot]      = (heap_lim > heap_base) ? 1 : 0;
    if (uheap_n[slot]) {
        uheap[slot][0].off  = 0;
        uheap[slot][0].size = heap_lim - heap_base;
        uheap[slot][0].used = 0;
    }
    for (int i = 1; i < UBLK_MAX; i++) uheap[slot][i].used = 0;
    vma_reset(slot);

    /* install the API table pointer into the image */
    {
        uint32_t slot_va = USER_BASE + api_off;
        uint32_t ap = USER_STUB;
        if (user_write(p->pd, slot_va, &ap, 4) != 0) goto fail;
    }

    /* user stack */
    for (uint32_t va = USER_STACK_TOP - USER_STACK_SIZE; va < USER_STACK_TOP;
         va += MM_PAGE_SIZE) {
        if (alloc_user_page(p, va, PAGE_RW | PAGE_USER) != 0) goto fail;
    }

    /* marshal argv onto the new stack */
    {
        int an = argc;
        if (an < 0) an = 0;
        if (an > 31) an = 31;
        uint32_t esp = USER_STACK_TOP;
        uint32_t argptr[32];
        for (int i = an - 1; i >= 0; i--) {
            const char *s = (argv && argv[i]) ? argv[i] : "";
            int len = str_len(s) + 1;
            esp -= (uint32_t)len;
            if (user_write(p->pd, esp, s, (uint32_t)len) != 0) goto fail;
            argptr[i] = esp;
        }
        esp &= ~3u;
        uint32_t zero = 0;
        esp -= 4; if (user_write(p->pd, esp, &zero, 4) != 0) goto fail;
        for (int i = an - 1; i >= 0; i--) {
            esp -= 4;
            if (user_write(p->pd, esp, &argptr[i], 4) != 0) goto fail;
        }
        uint32_t argv_ptr = esp;            /* address of the argv[] array */
        uint32_t ac = (uint32_t)an;
        /* stack layout expected by ce_main(argc, argv):
         *   [esp]   return address (exit stub)
         *   [esp+4] argc
         *   [esp+8] argv  -> the array                     */
        esp -= 4; if (user_write(p->pd, esp, &argv_ptr, 4) != 0) goto fail;
        esp -= 4; if (user_write(p->pd, esp, &ac, 4) != 0) goto fail;
        uint32_t ret = USER_EXIT_STUB;
        esp -= 4; if (user_write(p->pd, esp, &ret, 4) != 0) goto fail;
        p->user_esp = esp;
    }

    /* the low 24 bits of `entry` are the load offset (always 0); the high
     * byte is the program kind, which must never reach the entry address */
    p->user_entry = USER_BASE + (h->entry & 0x00FFFFFFu);
    build_user_frame(p, p->user_entry, p->user_esp);
    p->state = PROC_READY;              /* now it is safe to schedule */
    klog_add("PROC", p->name);
    kfree(tmp);
    return slot;

fail:
    kfree(tmp);
    proc_reap(slot);
    return -13;
}

/* ---- N3: memory owner + demand-page helpers ------------------------ */

int proc_mem_owner(int pid) {
    if (pid <= 0 || pid >= PROC_MAX) return 0;
    if (procs[pid].user_thread) {
        int tg = procs[pid].tgid;
        return (tg > 0 && tg < PROC_MAX) ? tg : pid;
    }
    return pid;
}

/* Map a fresh zeroed page for a VMA fault (or ensure it is already there).
 * Always uses the memory owner's page directory. */
int proc_map_user_page(int pid, uint32_t va, int writable) {
    if (pid <= 0 || pid >= PROC_MAX) return -1;
    proc_t *p = &procs[pid];
    if (!p->pd) return -1;
    va &= ~(MM_PAGE_SIZE - 1u);
    if (virt_to_phys(p->pd, va) != 0) return 0;
    void *pg = pfa_alloc0();
    if (!pg) return -1;
    uint32_t flags = PAGE_USER | PAGE_OWNED | (writable ? PAGE_RW : 0u);
    if (paging_map(p->pd, va, (uint32_t)pg, flags) != 0) {
        pfa_free(pg);
        return -1;
    }
    page_ref[((uint32_t)pg) >> MM_PAGE_SHIFT] = 1;
    p->npages++;
    return 0;
}

void proc_unmap_user_range(int pid, uint32_t start, uint32_t end) {
    if (pid <= 0 || pid >= PROC_MAX) return;
    proc_t *p = &procs[pid];
    if (!p->pd) return;
    start &= ~(MM_PAGE_SIZE - 1u);
    for (uint32_t va = start; va < end; va += MM_PAGE_SIZE) {
        uint32_t old = paging_unmap(p->pd, va);
        if ((old & PAGE_PRESENT) && (old & PAGE_OWNED)) {
            page_put(old & 0xFFFFF000u);
            if (p->npages > 0) p->npages--;
        }
    }
}

void proc_protect_user_range(int pid, uint32_t start, uint32_t end,
                             int writable) {
    if (pid <= 0 || pid >= PROC_MAX) return;
    proc_t *p = &procs[pid];
    if (!p->pd) return;
    start &= ~(MM_PAGE_SIZE - 1u);
    for (uint32_t va = start; va < end; va += MM_PAGE_SIZE)
        paging_set_user_prot(p->pd, va, writable);
}

/* ---- N3.4: first-fit user heap with free / coalescing -------------- */

static int uheap_grow(int owner, uint32_t need_end) {
    proc_t *p = &procs[owner];
    while (uheap_mapped[owner] < need_end) {
        if (uheap_mapped[owner] >= uheap_limit[owner]) return -1;
        if (alloc_user_page(p, uheap_mapped[owner], PAGE_RW | PAGE_USER) != 0)
            return -1;
        uheap_mapped[owner] += MM_PAGE_SIZE;
    }
    return 0;
}

void *proc_user_alloc(uint32_t size) {
    int me = current;
    if (me <= 0 || procs[me].state != PROC_RUNNING) return 0;
    int owner = proc_mem_owner(me);
    if (owner <= 0 || owner >= PROC_MAX || uheap_n[owner] <= 0) return 0;
    if (size == 0) size = 1;
    size = (size + 15u) & ~15u;

    for (int i = 0; i < uheap_n[owner]; i++) {
        ublk_t *b = &uheap[owner][i];
        if (b->used || b->size < size) continue;
        uint32_t off = b->off;
        if (b->size >= size + 32u && uheap_n[owner] < UBLK_MAX) {
            /* split: shift the tail up and insert the free remainder */
            for (int k = uheap_n[owner]; k > i + 1; k--)
                uheap[owner][k] = uheap[owner][k - 1];
            uheap_n[owner]++;
            ublk_t *rest = &uheap[owner][i + 1];
            rest->off  = off + size;
            rest->size = b->size - size;
            rest->used = 0;
            b->size = size;
        }
        if (uheap_grow(owner, uheap_base[owner] + off + b->size) != 0)
            return 0;
        b->used = 1;
        return (void *)(uheap_base[owner] + off);
    }
    return 0;
}

void proc_user_free(void *ptr) {
    int me = current;
    if (me <= 0 || !ptr) return;
    int owner = proc_mem_owner(me);
    if (owner <= 0 || owner >= PROC_MAX) return;
    uint32_t a = (uint32_t)ptr;
    if (a < uheap_base[owner] || a >= uheap_limit[owner]) return;
    uint32_t off = a - uheap_base[owner];
    for (int i = 0; i < uheap_n[owner]; i++) {
        ublk_t *b = &uheap[owner][i];
        if (b->off != off) continue;
        if (!b->used) return;                    /* double free */
        b->used = 0;
        if (i + 1 < uheap_n[owner] && !uheap[owner][i + 1].used &&
            b->off + b->size == uheap[owner][i + 1].off) {
            b->size += uheap[owner][i + 1].size;
            for (int k = i + 1; k + 1 < uheap_n[owner]; k++)
                uheap[owner][k] = uheap[owner][k + 1];
            uheap_n[owner]--;
        }
        if (i > 0 && !uheap[owner][i - 1].used &&
            uheap[owner][i - 1].off + uheap[owner][i - 1].size == b->off) {
            uheap[owner][i - 1].size += b->size;
            for (int k = i; k + 1 < uheap_n[owner]; k++)
                uheap[owner][k] = uheap[owner][k + 1];
            uheap_n[owner]--;
        }
        return;
    }
}

uint32_t proc_user_heap_used(int owner) {
    if (owner <= 0 || owner >= PROC_MAX) return 0;
    uint32_t used = 0;
    for (int i = 0; i < uheap_n[owner]; i++)
        if (uheap[owner][i].used) used += uheap[owner][i].size;
    return used;
}

uint32_t proc_user_heap_total(int owner) {
    if (owner <= 0 || owner >= PROC_MAX) return 0;
    return uheap_limit[owner] - uheap_base[owner];
}

int proc_wait(int pid) {
    if (pid <= 0 || pid >= PROC_MAX) return -1;
    if (procs[pid].state == PROC_FREE) return -1;
    if (current > 0 && procs[pid].state != PROC_ZOMBIE) {
        int me = current;
        procs[me].wait_pid = pid;
        procs[me].state = PROC_BLOCKED;
        for (;;) {
            if (procs[pid].state == PROC_ZOMBIE ||
                procs[pid].state == PROC_FREE) break;
            if (procs[me].state == PROC_RUNNING)   /* spurious wake: sleep again */
                procs[me].state = PROC_BLOCKED;
            __asm__ volatile ("sti; hlt; cli");
        }
        procs[me].wait_pid = 0;
        procs[me].state = PROC_RUNNING;
    } else {
        while (procs[pid].state != PROC_ZOMBIE) {
            /* let the timer interrupt, and with it the scheduler, run */
            __asm__ volatile ("sti; hlt; cli");
            if (procs[pid].state == PROC_FREE) return -1;
        }
    }
    if (procs[pid].state == PROC_FREE) return -1;
    int code = procs[pid].exit_code;
    proc_reap(pid);
    return code;
}

int proc_peek(int pid, int *code) {
    if (pid <= 0 || pid >= PROC_MAX) return -1;
    if (procs[pid].state == PROC_FREE) return -1;
    if (procs[pid].state == PROC_ZOMBIE) {
        if (code) *code = procs[pid].exit_code;
        return 1;
    }
    return 0;
}

void proc_reap_pid(int pid) {
    if (pid <= 0 || pid >= PROC_MAX) return;
    if (pid == current) return;
    if (procs[pid].state != PROC_ZOMBIE && procs[pid].state != PROC_FREE) return;
    if (procs[pid].state == PROC_ZOMBIE) proc_reap(pid);
}

int proc_kill(int pid) {
    if (pid <= 0 || pid >= PROC_MAX) return -1;
    if (procs[pid].state == PROC_FREE) return -1;
    if (pid == current) return -1;
    int code = (int)(PROC_EXIT_KILLED | 9);
    procs[pid].exit_code = code;   /* SIGKILL */
    if (!procs[pid].user_thread) proc_kill_threads_of(pid, code);
    proc_wake_waiters(pid);
    proc_reap(pid);
    return 0;
}

void proc_list(void) {
    static const char *st[] = { "free", "ready", "run", "zombie", "block" };
    vga_write(" PID  NAME              STATE    PAGES\n");
    for (int i = 0; i < PROC_MAX; i++) {
        if (procs[i].state == PROC_FREE) continue;
        vga_putc(' ');
        if (i >= 10) vga_putc((char)('0' + i / 10));
        else         vga_putc(' ');
        vga_putc((char)('0' + i % 10));
        vga_write("   ");
        for (int k = 0; k < 16; k++) vga_putc(procs[i].name[k] ? procs[i].name[k] : ' ');
        vga_write("  ");
        vga_write(st[procs[i].state]);
        for (int k = 0; k < 6; k++) vga_putc(' ');
        {
            char b[8]; int n = 0, v = procs[i].npages;
            if (v == 0) b[n++] = '0';
            while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
            while (n) vga_putc(b[--n]);
        }
        vga_write("\n");
    }
    vga_write("ticks: ");
    {
        char b[12]; int n = 0; uint32_t v = ticks;
        if (!v) b[n++] = '0';
        while (v) { b[n++] = (char)('0' + v % 10); v /= 10; }
        while (n) vga_putc(b[--n]);
    }
    vga_write("  (100 Hz scheduler tick)\n");
}

/* ------------------------------------------------------------------ */
/* boot                                                               */
/* ------------------------------------------------------------------ */

static void pic_remap(void) {
    outb(0x20, 0x11); io_wait();
    outb(0xA0, 0x11); io_wait();
    outb(0x21, 0x20); io_wait();      /* master IRQ0-7  -> vectors 0x20-0x27 */
    outb(0xA1, 0x28); io_wait();      /* slave  IRQ8-15 -> vectors 0x28-0x2F */
    outb(0x21, 0x04); io_wait();
    outb(0xA1, 0x02); io_wait();
    outb(0x21, 0x01); io_wait();
    outb(0xA1, 0x01); io_wait();
    outb(0x21, 0xFA);                 /* IRQ0 (PIT) + IRQ2 (cascade) */
    outb(0xA1, 0xEF);                 /* IRQ12 (PS/2 mouse) unmasked */
}

static void pit_init(uint32_t hz) {
    uint32_t div = 1193182u / hz;
    if (div > 0xFFFF) div = 0xFFFF;
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(div & 0xFF));
    outb(0x40, (uint8_t)((div >> 8) & 0xFF));
}

void proc_init(void) {
    for (int i = 0; i < PROC_MAX; i++) {
        procs[i].state = PROC_FREE;
        procs[i].pid = 0;
    }
    procs[0].pid = 0;                 /* slot 0 = kernel shell */
    procs[0].state = PROC_RUNNING;
    procs[0].name[0] = 'k'; procs[0].name[1] = 'e'; procs[0].name[2] = 'r';
    procs[0].name[3] = 'n'; procs[0].name[4] = 'e'; procs[0].name[5] = 'l';
    procs[0].name[6] = 0;
    procs[0].kstack_top = (uint32_t)kstacks[0] + PROC_KSTACK;
    procs[0].pd = paging_kernel_pd();
    procs[0].esp = 0;                 /* filled by the first tick */
    current = 0;
    slice = 0;

    gdt_set_kernel_stack(procs[0].kstack_top);
    pic_remap();
    pit_init(100);
    started = 1;
    __asm__ volatile ("sti");
}

int      proc_ready(void)        { return started; }
int      proc_count(void)        { return PROC_MAX; }
uint32_t proc_ticks(void)        { return ticks; }
int      proc_current_pid(void)  { return current; }   /* 0 = kernel */

/* =====================================================================
 * L2: static i386 ELF32 loader (ET_EXEC, EM_386), Linux ABI (L1).
 * Segments are rebased to USER_HIGH_BASE (1 GiB private window) so the
 * kernel's low identity map is never aliased.  Builds an i386 SysV stack
 * (argc/argv/envp/auxv) and marks the process PROC_ABI_LINUX.
 * ===================================================================== */
typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version;
    uint32_t e_entry, e_phoff, e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} __attribute__((packed)) elf32_ehdr_t;

typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} __attribute__((packed)) elf32_phdr_t;

#define ELF_PT_LOAD 1
#define ELF_ET_EXEC 2
#define ELF_EM_386  3

static void elf_zero_user(proc_t *p, uint32_t va, uint32_t len) {
    uint8_t z[256]; mem_zero(z, sizeof(z));
    while (len > 0) {
        uint32_t off = va & 0xFFFu, n = 4096 - off;
        if (n > len) n = len;
        if (off == 0 && n == 4096) {
            uint32_t phys = virt_to_phys(p->pd, va & ~0xFFFu);
            if (phys) mem_zero((uint8_t *)phys, 4096);
        } else {
            user_write(p->pd, va, z, n);
        }
        va += n; len -= n;
    }
}

int proc_spawn_elf(const char *path, int argc, char **argv) {
    if (!started || !path) return -1;
    int slot = free_slot();
    if (slot < 0) return -2;
    uint32_t clus = 0, size = 0;
    if (fs_resolve_file(path, &clus, &size) != 0) return -3;
    if (size < sizeof(elf32_ehdr_t) || size > 512 * 1024) return -4;
    uint8_t *img = (uint8_t *)kmalloc(size + 8);
    if (!img) return -5;
    if (fat_read_file(clus, size, (char *)img) != 0) { kfree(img); return -6; }
    elf32_ehdr_t *eh = (elf32_ehdr_t *)img;
    if (eh->e_ident[0] != 0x7f || eh->e_ident[1] != 'E' ||
        eh->e_ident[2] != 'L' || eh->e_ident[3] != 'F' ||
        eh->e_ident[4] != 1 || eh->e_ident[5] != 1) { kfree(img); return -7; }
    if (eh->e_type != ELF_ET_EXEC || eh->e_machine != ELF_EM_386 ||
        eh->e_phentsize < sizeof(elf32_phdr_t) || eh->e_phnum == 0 ||
        eh->e_phoff + eh->e_phnum * eh->e_phentsize > size) { kfree(img); return -8; }

    /* find lowest PT_LOAD vaddr (rebase origin) */
    uint32_t min_va = 0xFFFFFFFFu, max_va = 0, tmp;
    for (int i = 0; i < eh->e_phnum; i++) {
        elf32_phdr_t *ph = (elf32_phdr_t *)(img + eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0) continue;
        if (ph->p_vaddr < min_va) min_va = ph->p_vaddr;
        tmp = ph->p_vaddr + ph->p_memsz;
        if (tmp > max_va) max_va = tmp;
        if (ph->p_offset + ph->p_filesz > size) { kfree(img); return -9; }
    }
    if (min_va == 0xFFFFFFFFu || (max_va - min_va) > 256 * 1024 * 1024) {
        kfree(img); return -10;
    }

    proc_t *p = &procs[slot];
    mem_zero(p, sizeof(*p));
    p->pid = slot;
    p->state = PROC_RUNNING;
    p->parent = current;
    p->abi_mode = PROC_ABI_LINUX;
    {
        const char *base = path;
        for (const char *q = path; *q; q++) if (*q == '/') base = q + 1;
        int i = 0;
        while (base[i] && i < (int)sizeof(p->name) - 1) { p->name[i] = base[i]; i++; }
        p->name[i] = 0;
    }
    uint32_t pt = 0;
    p->pd = paging_new_pd(&pt);
    if (!p->pd) { kfree(img); p->state = PROC_FREE; return -12; }
    p->kstack_top = (uint32_t)kstacks[slot] + PROC_KSTACK;

    /* load PT_LOAD segments rebased to USER_HIGH_BASE */
    for (int i = 0; i < eh->e_phnum; i++) {
        elf32_phdr_t *ph = (elf32_phdr_t *)(img + eh->e_phoff + i * eh->e_phentsize);
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0) continue;
        uint32_t va = USER_HIGH_BASE + (ph->p_vaddr - min_va);
        uint32_t n = ph->p_filesz;
        uint32_t copied = 0;
        while (copied < n) {
            uint32_t pg = va & ~0xFFFu, off = va & 0xFFFu;
            uint32_t phys = virt_to_phys(p->pd, pg);
            if (!phys) {
                if (alloc_user_page(p, pg, PAGE_RW | PAGE_USER) != 0) goto fail;
                phys = virt_to_phys(p->pd, pg);
            }
            uint32_t take = 4096 - off;
            if (take > n - copied) take = n - copied;
            mem_copy((uint8_t *)phys + off, img + ph->p_offset + copied, take);
            va += take; copied += take;
        }
        /* zero BSS tail (p_memsz > p_filesz) */
        if (ph->p_memsz > ph->p_filesz)
            elf_zero_user(p, USER_HIGH_BASE + (ph->p_vaddr - min_va) + ph->p_filesz,
                          ph->p_memsz - ph->p_filesz);
    }

    /* user stack (same low window as CE) */
    for (uint32_t va = USER_STACK_TOP - USER_STACK_SIZE; va < USER_STACK_TOP;
         va += MM_PAGE_SIZE) {
        if (alloc_user_page(p, va, PAGE_RW | PAGE_USER) != 0) goto fail;
    }
    /* i386 SysV initial stack: argc, argv[], NULL, envp[], NULL, auxv[] */
    {
        uint32_t esp = USER_STACK_TOP;
        int an = argc; if (an < 0) an = 0; if (an > 31) an = 31;
        uint32_t argptr[32];
        for (int i = an - 1; i >= 0; i--) {
            const char *s = (argv && argv[i]) ? argv[i] : "";
            int len = str_len(s) + 1;
            esp -= (uint32_t)len;
            if (user_write(p->pd, esp, s, (uint32_t)len) != 0) goto fail;
            argptr[i] = esp;
        }
        esp &= ~3u;
        uint32_t zero = 0;
        /* AT_NULL auxiliary vector entry (2 words) */
        esp -= 4; if (user_write(p->pd, esp, &zero, 4) != 0) goto fail;
        esp -= 4; if (user_write(p->pd, esp, &zero, 4) != 0) goto fail;
        /* envp terminator (empty environment) */
        esp -= 4; if (user_write(p->pd, esp, &zero, 4) != 0) goto fail;
        /* argv terminator */
        esp -= 4; if (user_write(p->pd, esp, &zero, 4) != 0) goto fail;
        for (int i = an - 1; i >= 0; i--) {
            esp -= 4;
            if (user_write(p->pd, esp, &argptr[i], 4) != 0) goto fail;
        }
        /* final SysV stack from low to high: argc, argv[0..n-1], NULL,
         * envp[] (empty -> NULL), auxv[] (AT_NULL,0), strings. */
        uint32_t ac = (uint32_t)an;
        esp -= 4; if (user_write(p->pd, esp, &ac, 4) != 0) goto fail;       /* argc */
        p->user_esp = esp;
    }
    /* Reserve the ELF image's VA range as an occupied VMA so later mmap2()
     * calls never hand out anonymous pages overlapping our own code/data.
     * (Without this, vma_mmap starts at 0x40000000 -- the same base the ELF
     * was rebased to -- and mprotect/munmap corrupt the running image.) */
    {
        uint32_t span = max_va - min_va;
        span = (span + 0xFFFu) & ~0xFFFu;
        vma_reset(slot);
        vma_mmap(slot, USER_HIGH_BASE, span,
                 VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC,
                 VMA_MAP_ANON | VMA_MAP_FIXED);
    }
    uint32_t entry = USER_HIGH_BASE + (eh->e_entry - min_va);
    kfree(img);
    p->user_entry = entry;
    build_user_frame(p, entry, p->user_esp);
    p->state = PROC_READY;
    klog_add("PROC", p->name);
    return slot;
fail:
    kfree(img);
    proc_reap(slot);
    return -13;
}
