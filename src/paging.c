/* paging.c - identity map for the kernel + private windows for processes. */

#include "paging.h"
#include "mm.h"

#define PD_ENTRIES 1024
#define KERNEL_MAPPED_MIB 512u
#define KERNEL_PTS (KERNEL_MAPPED_MIB / 4u)      /* one PT covers 4 MiB */

static uint32_t kernel_pd[PD_ENTRIES] __attribute__((aligned(4096)));
static uint32_t kernel_pts[KERNEL_PTS][PD_ENTRIES] __attribute__((aligned(4096)));
static uint32_t current_pd;
static int      paging_on;

static inline void *phys_ptr(uint32_t p) { return (void *)p; }   /* identity */

static void zero_page(uint32_t *p) {
    for (uint32_t i = 0; i < PD_ENTRIES; i++) p[i] = 0;
}

void paging_init(void) {
    zero_page(kernel_pd);
    for (uint32_t i = 0; i < KERNEL_PTS; i++) zero_page(kernel_pts[i]);

    uint32_t limit = pfa_max_addr();
    for (uint32_t i = 0; i < KERNEL_PTS; i++) {
        uint32_t base = i * 0x400000u;
        if (base >= limit) break;
        /* map the pages of this 4 MiB region that physically exist */
        for (uint32_t j = 0; j < PD_ENTRIES; j++) {
            uint32_t phys = base + j * MM_PAGE_SIZE;
            if (phys >= limit) break;
            kernel_pts[i][j] = phys | PAGE_PRESENT | PAGE_RW;   /* supervisor */
        }
        kernel_pd[i] = (uint32_t)&kernel_pts[i][0] | PAGE_PRESENT | PAGE_RW;
    }

    __asm__ volatile ("mov %0, %%cr3" : : "r"((uint32_t)&kernel_pd[0]) : "memory");
    current_pd = (uint32_t)&kernel_pd[0];

    uint32_t cr0;
    __asm__ volatile ("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u;          /* PG */
    cr0 |= 0x00010000u;          /* WP: honour read-only in ring 0 too */
    __asm__ volatile ("mov %0, %%cr0" : : "r"(cr0) : "memory");
    paging_on = 1;
}

int      paging_enabled(void)     { return paging_on; }
uint32_t paging_kernel_pd(void)   { return (uint32_t)&kernel_pd[0]; }
uint32_t paging_current_pd(void)  { return current_pd; }

void paging_switch(uint32_t pd_phys) {
    if (!pd_phys || pd_phys == current_pd) return;
    current_pd = pd_phys;
    __asm__ volatile ("mov %0, %%cr3" : : "r"(pd_phys) : "memory");
}

uint32_t paging_new_pd(uint32_t *pt_out) {
    /* N3.1: only the page directory is allocated here.  Page tables for the
     * low + high user windows are created on demand by paging_map(), so a
     * fresh process costs 4 KiB instead of pre-allocating 1 MiB of tables. */
    uint32_t *pd = (uint32_t *)pfa_alloc0();
    if (!pd) return 0;
    /* share every kernel mapping (U/S=0 keeps ring 3 out) */
    for (uint32_t i = 0; i < PD_ENTRIES; i++) pd[i] = kernel_pd[i];
    /* The low window overlaps the kernel identity map at PDE 8 (32..36 MiB,
     * reserved in mm.c); drop that supervisor mapping so paging_map() can
     * install the process-private PT.  High-window PDEs are already zero. */
    pd[USER_BASE >> 22] = 0;
    for (uint32_t idx = USER_HIGH_BASE >> 22;
         idx <= (USER_HIGH_LIMIT - 1u) >> 22; idx++)
        pd[idx] = 0;
    if (pt_out) *pt_out = 0;
    return (uint32_t)pd;
}

void paging_free_pd(uint32_t pd_phys) {
    if (!pd_phys || pd_phys == (uint32_t)&kernel_pd[0]) return;
    uint32_t *pd = (uint32_t *)pd_phys;
    for (uint32_t idx = 0; idx < PD_ENTRIES; idx++) {
        uint32_t pde = pd[idx];
        if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) continue;
        uint32_t pt = pde & 0xFFFFF000u;
        if (pt) pfa_free((void *)pt);
        pd[idx] = 0;
    }
    pfa_free((void *)pd);
}

static int paging_user_va(uint32_t vaddr) {
    return (vaddr >= USER_BASE && vaddr < USER_LIMIT) ||
           (vaddr >= USER_HIGH_BASE && vaddr < USER_HIGH_LIMIT);
}

int paging_map(uint32_t pd_phys, uint32_t vaddr, uint32_t phys, uint32_t flags) {
    if (!pd_phys) return -1;
    if (!paging_user_va(vaddr)) return -1;
    if ((vaddr | phys) & (MM_PAGE_SIZE - 1)) return -1;
    uint32_t *pd = (uint32_t *)pd_phys;
    uint32_t idx = vaddr >> 22;
    uint32_t pde = pd[idx];
    if (!(pde & PAGE_PRESENT)) {
        uint32_t *npt = (uint32_t *)pfa_alloc0();
        if (!npt) return -1;
        pd[idx] = (uint32_t)npt | PAGE_PRESENT | PAGE_RW | PAGE_USER;
        pde = pd[idx];
    } else if (!(pde & PAGE_USER)) {
        return -1;                   /* never overwrite a kernel PDE */
    }
    uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
    pt[(vaddr >> 12) & 0x3FF] = (phys & 0xFFFFF000u) | (flags & 0xFFFu) | PAGE_PRESENT;
    /* the TLB may hold a stale entry for this page in the current space */
    if (pd_phys == current_pd) {
        __asm__ volatile ("invlpg (%0)" : : "r"(vaddr) : "memory");
    }
    return 0;
}

uint32_t paging_unmap(uint32_t pd_phys, uint32_t vaddr) {
    if (!pd_phys || !paging_user_va(vaddr)) return 0;
    uint32_t *pd = (uint32_t *)pd_phys;
    uint32_t pde = pd[vaddr >> 22];
    if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) return 0;
    uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
    uint32_t i = (vaddr >> 12) & 0x3FF;
    uint32_t old = pt[i];
    if (!(old & PAGE_PRESENT)) return 0;
    pt[i] = 0;
    if (pd_phys == current_pd)
        __asm__ volatile ("invlpg (%0)" : : "r"(vaddr) : "memory");
    return old;
}

int paging_set_user_prot(uint32_t pd_phys, uint32_t vaddr, int writable) {
    if (!pd_phys || !paging_user_va(vaddr)) return -1;
    uint32_t *pd = (uint32_t *)pd_phys;
    uint32_t pde = pd[vaddr >> 22];
    if (!(pde & PAGE_PRESENT) || !(pde & PAGE_USER)) return 0;  /* not mapped */
    uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
    uint32_t i = (vaddr >> 12) & 0x3FF;
    uint32_t pte = pt[i];
    if (!(pte & PAGE_PRESENT)) return 0;
    uint32_t nw = (writable && !(pte & PAGE_COW)) ? PAGE_RW : 0;
    uint32_t np = (pte & ~PAGE_RW) | nw;
    if (np != pte) {
        pt[i] = np;
        if (pd_phys == current_pd)
            __asm__ volatile ("invlpg (%0)" : : "r"(vaddr) : "memory");
    }
    return 0;
}

int paging_is_user(uint32_t vaddr) {
    return paging_user_va(vaddr);
}

uint32_t paging_virt_to_phys(uint32_t pd_phys, uint32_t vaddr) {
    if (!pd_phys) return 0;
    uint32_t *pd = (uint32_t *)pd_phys;
    uint32_t pde = pd[vaddr >> 22];
    if (!(pde & PAGE_PRESENT)) return 0;
    uint32_t *pt = (uint32_t *)(pde & 0xFFFFF000u);
    uint32_t pte = pt[(vaddr >> 12) & 0x3FF];
    if (!(pte & PAGE_PRESENT)) return 0;
    /* Keep the page offset: a 4 KiB-mapped user buffer can be 128-byte
     * aligned without being page-aligned, and bus-master descriptors need
     * the exact address including that offset. */
    return (pte & 0xFFFFF000u) | (vaddr & 0xFFFu);
}

/* Reserved scratch VA for user-mode MMIO.  Main stack ends at 0x2388000,
 * user-thread stacks occupy 0x23F4000..0x23FF000, and the stub page is at
 * 0x23FF000.  This window sits in the clear gap between them (1 MiB), so a
 * driver never collides with stacks even if it later spawns user threads. */
#define USER_MMIO_SCRATCH  0x23E0000u
#define USER_MMIO_END      0x23F0000u
/* DMA window: the gap between the top of the main thread stack (0x2388000 +
 * 32 KiB) and the MMIO scratch page.  Deliberately a FIXED address rather
 * than a bump allocator: a player maps exactly one physically-contiguous
 * buffer, and re-running the program must not leak the window.  mmio_map and
 * dma_alloc therefore never tread on each other. */
#define USER_DMA_SCRATCH  0x2390000u
#define USER_DMA_END      0x23E0000u       /* 320 KiB of DMA space */

uint32_t paging_map_user_dma(uint32_t pd_phys, uint32_t phys, uint32_t size) {
    uint32_t off;
    if (!pd_phys || !size) return 0;
    if ((phys | size) & (MM_PAGE_SIZE - 1)) return 0;   /* caller page-aligns */
    if (size > USER_DMA_END - USER_DMA_SCRATCH) return 0;
    for (off = 0; off < size; off += MM_PAGE_SIZE) {
        if (paging_map(pd_phys, USER_DMA_SCRATCH + off, phys + off,
                       PAGE_RW | PAGE_USER | PAGE_PCD | PAGE_PWT) != 0)
            return 0;
    }
    return USER_DMA_SCRATCH;
}

uint32_t paging_map_user_mmio(uint32_t pd_phys, uint32_t phys, uint32_t size) {
    static uint32_t next = USER_MMIO_SCRATCH;
    if (!pd_phys || !size) return 0;
    if ((phys | size) & (MM_PAGE_SIZE - 1)) return 0;   /* caller page-aligns */
    uint32_t base = next;
    if (base + size > USER_MMIO_END) { base = USER_MMIO_SCRATCH; next = base; }
    if (base + size > USER_MMIO_END) return 0;
    next = base + size;
    for (uint32_t off = 0; off < size; off += MM_PAGE_SIZE) {
        if (paging_map(pd_phys, base + off, phys + off,
                       PAGE_RW | PAGE_USER | PAGE_PCD | PAGE_PWT) != 0)
            return 0;
    }
    return base;
}

/* Identity-map a non-RAM physical range (PCI MMIO).  The boot map stops at
 * the top of usable RAM, so a device BAR -- the VMware SVGA framebuffer sits
 * around 0xE0000000 -- has no mapping at all and the first pixel write raises
 * a page fault that kills the app and leaves the screen black.  We allocate
 * one page table per 4 MiB chunk on demand and fill it with identity entries,
 * supervisor-only, then reload CR3 so the current address space picks it up. */
int paging_map_mmio(uint32_t phys, uint32_t size) {
    if (!paging_on || !size) return 0;
    uint32_t first = (phys >> 22);
    uint32_t last  = ((phys + size - 1u) >> 22);
    if (last >= PD_ENTRIES) last = PD_ENTRIES - 1;
    for (uint32_t pde = first; pde <= last; pde++) {
        if (kernel_pd[pde] & PAGE_PRESENT) continue;
        uint32_t *pt = (uint32_t *)pfa_alloc0();
        if (!pt) return -1;
        for (uint32_t i = 0; i < PD_ENTRIES; i++)
            pt[i] = ((pde << 22) + i * MM_PAGE_SIZE) | PAGE_PRESENT | PAGE_RW;
        kernel_pd[pde] = (uint32_t)pt | PAGE_PRESENT | PAGE_RW;
        if (current_pd && current_pd != (uint32_t)&kernel_pd[0])
            ((uint32_t *)current_pd)[pde] = kernel_pd[pde];
    }
    __asm__ volatile ("mov %%cr3, %%eax\n\tmov %%eax, %%cr3" ::: "eax", "memory");
    return 0;
}
