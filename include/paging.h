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
/* x86 PTE cache attributes: needed when mapping PCI MMIO into user space so
 * register reads are not served from a stale cache line. */
#define PAGE_PWT     0x008u
#define PAGE_PCD     0x010u
/* Software bit (x86 AVL bit 9): the page is shared copy-on-write.  A
 * write raises #PF; proc_handle_cow_fault() then makes a private copy. */
#define PAGE_COW     0x200u
/* Software bit (x86 AVL bit 8): this frame belongs to the process and is
 * freed (through the COW refcount) when the address space is torn down.
 * MMIO/DMA scratch mappings are present but deliberately lack this bit so
 * a walk never hands a device BAR or kernel-heap frame to page_put(). */
#define PAGE_OWNED   0x100u

#define USER_BASE       0x2000000u        /* CE_LOAD_BASE */
/* Legacy low window: image, heap, stacks, syscall stubs.  Kept at the same
 * address/size so every existing .ce binary loads unchanged. */
#define USER_WINDOW     0x00400000u       /* 4 MiB */
#define USER_LIMIT      (USER_BASE + USER_WINDOW)
/* N3.1: 1 GiB extended user window, placed above the 512 MiB kernel identity
 * map.  The kernel accesses page frames and the kernel heap through their
 * identity address, so giving user mappings those same low VAs would alias
 * kernel objects; the high window is private to processes and is where the
 * VMA / mmap allocator hands out demand-paged memory. */
#define USER_HIGH_BASE   0x40000000u      /* PDE 256 */
#define USER_HIGH_WINDOW 0x40000000u      /* 1 GiB */
#define USER_HIGH_LIMIT  (USER_HIGH_BASE + USER_HIGH_WINDOW)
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
 * aligned and vaddr must lie in [USER_BASE, USER_LIMIT).
 * The page table covering vaddr is allocated on demand (N3.1). */
int      paging_map(uint32_t pd_phys, uint32_t vaddr, uint32_t phys, uint32_t flags);

/* Clear one present user PTE; returns the old PTE value (0 when it was
 * already absent) so the caller can inspect PAGE_OWNED and free the frame. */
uint32_t paging_unmap(uint32_t pd_phys, uint32_t vaddr);

/* Update the RW bit of an already-present user PTE (N3.3 mprotect).
 * COW pages keep RW clear so the write still takes the COW path.
 * Returns 0 on success (including "was not present"), -1 on bad input. */
int      paging_set_user_prot(uint32_t pd_phys, uint32_t vaddr, int writable);

/* Is `vaddr` inside the per-process user window? */
int      paging_is_user(uint32_t vaddr);

/* Resolve a virtual address to its physical page in a given page directory.
 * Returns the 4 KiB-aligned physical address, or 0 when unmapped.  Used by
 * the user-mode driver ABI so a CE process can hand a real DMA pointer to
 * a bus-master device. */
uint32_t paging_virt_to_phys(uint32_t pd_phys, uint32_t vaddr);

/* Map a PCI memory BAR into the current user process' private window with
 * PAGE_USER + cache-disabled attributes, so a ring-3 driver can touch device
 * registers directly.  Uses a reserved scratch VA range near the top of the
 * window.  Returns the user VA, or 0 on failure. */
uint32_t paging_map_user_mmio(uint32_t pd_phys, uint32_t phys, uint32_t size);

/* Map a physically-CONTIGUOUS RAM range into the caller's user window so a
 * bus master can DMA out of it.  This exists because proc_user_alloc() hands
 * out pages one at a time (each with its own private mapping), so a user
 * buffer of any size is scattered over physical memory -- fine for a CPU
 * buffer, useless as a DMA descriptor target for devices that only take a
 * single base address (the ES1371 has exactly one programme register).
 *
 * The caller must have obtained the RAM from kmalloc(): the kernel heap is
 * one contiguous arena, and the kernel is identity-mapped, so a kmalloc
 * pointer is already a physical address.  Uses a scratch window separate
 * from the MMIO one so a driver can map both a BAR and a DMA buffer.
 * Returns the user VA, or 0 on failure. */
uint32_t paging_map_user_dma(uint32_t pd_phys, uint32_t phys, uint32_t size);

/* Identity-map a physical range that is *not* RAM -- PCI MMIO such as the
 * VMware SVGA linear framebuffer at 0xE0000000.  The boot map only covers
 * real memory, so without this every access to a device BAR page-faults.
 * The range is mapped supervisor-only in the kernel PD and in the PD that
 * is currently loaded, and all later process PDs inherit it. */
int      paging_map_mmio(uint32_t phys, uint32_t size);

#endif
