#ifndef MM_H
#define MM_H

#include <stdint.h>

/*
 * CatOS physical memory management.
 *
 *   pfa_*   4 KiB page-frame allocator driven by the GRUB multiboot mmap.
 *           All frames below MM_MAX_PHYS are tracked in a static bitmap, so
 *           pfa_alloc()/pfa_free() are O(1)-ish and never touch the disk.
 *
 *   kheap_* kernel heap built on a reserved 16 MiB arena: address-ordered
 *           first-fit free list with forward/backward coalescing.  This is
 *           what kmalloc() hands out; the CE alloc() syscall also uses it
 *           once the process heap is retired.
 */

#define MM_PAGE_SHIFT   12
#define MM_PAGE_SIZE    4096u
#define MM_MAX_PHYS     (512u * 1024u * 1024u)
#define MM_MAX_PAGES    (MM_MAX_PHYS / MM_PAGE_SIZE)

/* Preferred kernel-heap arena: identity-mapped at 64 MiB, 16 MiB long.
 * Small machines cannot afford that, so mm_init() relocates the arena
 * (and shrinks it) to fit the RAM the firmware actually reported --
 * heap_base()/kheap_arena() return the placement that was chosen. */
#define KHEAP_BASE      0x04000000u
#define KHEAP_SIZE      (16u * 1024u * 1024u)

/* ---- physical frame allocator ---- */
void     mm_init(uint32_t mb_info_addr);
void    *pfa_alloc(void);
void    *pfa_alloc_contig(uint32_t npages);   /* contiguous run */           /* one zeroed? no - raw frame, may be dirty */
void    *pfa_alloc0(void);          /* one zeroed frame */
void    *pfa_alloc_at(uint32_t phys_addr);   /* exact frame, NULL if taken */
int      pfa_free(void *addr);      /* returns frame to the pool */
int      pfa_reserve(uint32_t addr, uint32_t len);
int      pfa_is_free(uint32_t addr);
uint32_t pfa_total_pages(void);
uint32_t pfa_free_pages(void);
uint32_t pfa_used_pages(void);
uint32_t pfa_max_addr(void);        /* end of the highest usable range */
int      pfa_ready(void);

/* ---- kernel heap ---- */
void     kheap_init(void);
void    *kmalloc(uint32_t size);
void    *kzalloc(uint32_t size);
void    *krealloc(void *p, uint32_t size);
void     kfree(void *p);
uint32_t kheap_used(void);          /* payload bytes currently allocated */
uint32_t kheap_peak(void);
uint32_t kheap_arena(void);         /* arena size in bytes */
uint32_t kheap_base(void);          /* arena physical/virtual base */
uint32_t kheap_alloc_count(void);
uint32_t kheap_free_count(void);
uint32_t kheap_fail_count(void);
int      kheap_walk(void);          /* 0 = consistent, -1 = corrupt */
uint32_t kheap_fragments(void);     /* free blocks in the list */

#endif
