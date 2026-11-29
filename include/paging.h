#ifndef PAGING_H
#define PAGING_H

#include <stdint.h>

/* CatOS paging.
 *
 * The kernel runs on an identity map of the first 512 MiB (4 KiB pages,
 * supervisor only), which covers the kernel image at 16 MiB, the VGA
 * window, the multiboot structures and the kernel heap at 64 MiB.
 *
 * A user process gets its own page directory: the kernel entries are
 * shared (same page tables, U/S=0) and only the 4 MiB window at
 * USER_BASE is replaced by a private page table with U/S=1.  That window
 * holds the CE image, its bss, the user stack and the syscall stubs, so
 * two processes can run the same .ce at the same virtual address without
 * seeing each other's memory.
 */

#define PAGE_PRESENT 0x001u
#define PAGE_RW      0x002u
#define PAGE_USER    0x004u
/* Software bit (x86 AVL bit 9): the page is shared copy-on-write.  A
 * write raises #PF; proc_handle_cow_fault() then makes a private copy. */
#define PAGE_COW     0x200u

#define USER_BASE       0x2000000u        /* CE_LOAD_BASE */
#define USER_WINDOW     0x00400000u       /* one page table covers 4 MiB */
#define USER_LIMIT      (USER_BASE + USER_WINDOW)
#define USER_STUB       0x23FF000u        /* last page: syscall trampolines */
#define USER_EXIT_STUB  0x23FFF00u        /* "exit(0)" trampoline */
#define USER_STACK_TOP  0x2388000u
#define USER_STACK_SIZE 0x8000u           /* 32 KiB */
/* Phase 3: one unmapped page below the stack.  The user heap stops here,
 * so an overflowing stack hits an absent page and raises #PF (diagnosed as
 * STACK OVERFLOW) instead of silently corrupting the heap. */
#define USER_GUARD_PAGE (USER_STACK_TOP - USER_STACK_SIZE - 4096u)

/* Phase 10: user-thread stacks live in the slack between the main stack
 * top (0x2388000) and the syscall stub page (0x23FF000) -- about 476 KiB
 * that nothing else uses.  Each proc slot gets its own 16 KiB slice, so a
 * thread never collides with the process stack or the heap. */
#define USER_THREAD_STACK_TOP   USER_STUB
#define USER_THREAD_STACK_SIZE  0x4000u
#define USER_MAX_THREAD_SLOT    28      /* 28 * 16 KiB = 448 KiB, fits */

void     paging_init(void);
int      paging_enabled(void);
uint32_t paging_kernel_pd(void);
uint32_t paging_current_pd(void);
void     paging_switch(uint32_t pd_phys);

/* Create/destroy a process address space.  Returns the PD physical
 * address (0 on failure), or the PT physical address via *pt_out. */
uint32_t paging_new_pd(uint32_t *pt_out);
void     paging_free_pd(uint32_t pd_phys);

/* Map one page inside the user window of `pd`.  vaddr/phys must be 4 KiB
 * aligned and vaddr must lie in [USER_BASE, USER_LIMIT). */
int      paging_map(uint32_t pd_phys, uint32_t vaddr, uint32_t phys, uint32_t flags);

/* Is `vaddr` inside the per-process user window? */
int      paging_is_user(uint32_t vaddr);

/* Identity-map a physical range that is *not* RAM -- PCI MMIO such as the
 * VMware SVGA linear framebuffer at 0xE0000000.  The boot map only covers
 * real memory, so without this every access to a device BAR page-faults.
 * The range is mapped supervisor-only in the kernel PD and in the PD that
 * is currently loaded, and all later process PDs inherit it. */
int      paging_map_mmio(uint32_t phys, uint32_t size);

#endif
