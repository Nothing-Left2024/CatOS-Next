#ifndef VMA_H
#define VMA_H

#include <stdint.h>

/* N3.2/N3.3: virtual memory areas (anonymous demand-paged regions).
 *
 * Each process (keyed by its tgid so threads share the mapping list) owns
 * a small table of page-aligned regions.  mmap() only records a region;
 * the first access raises #PF and the fault handler maps a zeroed frame.
 * munmap() drops the PTEs and frees the frames through the COW refcount.
 * Addresses live in the high part of the 1 GiB user window, well clear of
 * the historical low layout (image, heap, stacks, stubs). */

#define VMA_MAX          32
#define VMA_PROT_READ    1
#define VMA_PROT_WRITE   2
#define VMA_PROT_EXEC    4          /* recorded, not enforced (no NX on i386) */
#define VMA_MAP_ANON     1
#define VMA_MAP_FIXED    0x10

/* first address handed to anonymous mappings: the 1 GiB high user window
 * (USER_HIGH_BASE .. USER_HIGH_LIMIT, above the kernel identity map) */
#define VMA_MMAP_MIN     0x40000000u

typedef struct vma {
    uint32_t start;                 /* page aligned, inclusive */
    uint32_t end;                   /* page aligned, exclusive */
    int      prot;
    int      used;
} vma_t;

void     vma_reset(int pid);
void     vma_fork(int parent_pid, int child_pid);
uint32_t vma_mmap(int pid, uint32_t addr_hint, uint32_t len, int prot,
                  int flags);
int      vma_munmap(int pid, uint32_t addr, uint32_t len);
int      vma_mprotect(int pid, uint32_t addr, uint32_t len, int prot);
int      vma_fault(int pid, uint32_t cr2, uint32_t err);
int      vma_count(int pid);
int      vma_contains(int pid, uint32_t va);

#endif
