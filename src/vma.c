/* vma.c - anonymous demand-paged regions + mmap/munmap/mprotect (N3.2/N3.3).
 *
 * The page tables themselves are managed by paging.c (on-demand PTs) and
 * proc.c (frame ownership/refcount); this file only tracks which ranges a
 * process is allowed to fault in and applies protection changes. */
#include "vma.h"
#include "paging.h"
#include "mm.h"
#include "proc.h"

static vma_t vmas[PROC_MAX][VMA_MAX];

static int owner_ok(int pid) { return pid > 0 && pid < PROC_MAX; }

void vma_reset(int pid) {
    if (!owner_ok(pid)) return;
    for (int i = 0; i < VMA_MAX; i++) {
        vmas[pid][i].used = 0;
        vmas[pid][i].start = vmas[pid][i].end = 0;
        vmas[pid][i].prot = 0;
    }
}

void vma_fork(int parent_pid, int child_pid) {
    if (!owner_ok(parent_pid) || !owner_ok(child_pid)) return;
    for (int i = 0; i < VMA_MAX; i++) vmas[child_pid][i] = vmas[parent_pid][i];
}

static uint32_t round_up_page(uint32_t v) {
    return (v + MM_PAGE_SIZE - 1u) & ~(MM_PAGE_SIZE - 1u);
}

static int overlaps(int pid, uint32_t s, uint32_t e) {
    for (int i = 0; i < VMA_MAX; i++) {
        vma_t *v = &vmas[pid][i];
        if (!v->used) continue;
        if (s < v->end && e > v->start) return 1;
    }
    return 0;
}

int vma_count(int pid) {
    if (!owner_ok(pid)) return 0;
    int n = 0;
    for (int i = 0; i < VMA_MAX; i++) if (vmas[pid][i].used) n++;
    return n;
}

int vma_contains(int pid, uint32_t va) {
    if (!owner_ok(pid)) return 0;
    for (int i = 0; i < VMA_MAX; i++) {
        vma_t *v = &vmas[pid][i];
        if (v->used && va >= v->start && va < v->end) return 1;
    }
    return 0;
}

uint32_t vma_mmap(int pid, uint32_t addr_hint, uint32_t len, int prot,
                  int flags) {
    if (!owner_ok(pid) || len == 0) return 0;
    if (!(flags & VMA_MAP_ANON)) return 0;         /* only anonymous today */
    if (prot < 0) prot = 0;
    if (prot & ~(VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC)) return 0;
    if (len > USER_HIGH_WINDOW) return 0;

    uint32_t pages = round_up_page(len);
    int slot = -1;
    for (int i = 0; i < VMA_MAX; i++)
        if (!vmas[pid][i].used) { slot = i; break; }
    if (slot < 0) return 0;

    uint32_t start = 0;
    if (flags & VMA_MAP_FIXED) {
        if (!addr_hint) return 0;
        start = addr_hint & ~(MM_PAGE_SIZE - 1u);
        if (start < VMA_MMAP_MIN || start + pages > USER_HIGH_LIMIT ||
            start + pages < start)
            return 0;
        if (overlaps(pid, start, start + pages)) return 0;
    } else {
        start = addr_hint ? (addr_hint & ~(MM_PAGE_SIZE - 1u)) : VMA_MMAP_MIN;
        if (start < VMA_MMAP_MIN) start = VMA_MMAP_MIN;
        while (start + pages <= USER_HIGH_LIMIT) {
            uint32_t next = start;
            int clash = 0;
            for (int i = 0; i < VMA_MAX; i++) {
                vma_t *v = &vmas[pid][i];
                if (!v->used) continue;
                if (start < v->end && start + pages > v->start) {
                    clash = 1;
                    if (v->end > next) next = v->end;
                }
            }
            if (!clash) break;
            start = round_up_page(next);
        }
        if (start + pages > USER_HIGH_LIMIT || start + pages < start) return 0;
    }

    vma_t *v = &vmas[pid][slot];
    v->start = start;
    v->end = start + pages;
    v->prot = prot;
    v->used = 1;
    return start;
}

/* Remove/split VMA entries overlapping [start,end) and unmap their pages. */
static void vma_drop_range(int pid, uint32_t start, uint32_t end) {
    for (int i = 0; i < VMA_MAX; i++) {
        vma_t *v = &vmas[pid][i];
        if (!v->used) continue;
        if (end <= v->start || start >= v->end) continue;
        uint32_t os = start > v->start ? start : v->start;
        uint32_t oe = end < v->end ? end : v->end;
        proc_unmap_user_range(pid, os, oe);
        if (start <= v->start && end >= v->end) {
            v->used = 0;
        } else if (start > v->start && end < v->end) {
            /* split: keep [v->start,start) and add [end,v->end) */
            int slot = -1;
            for (int k = 0; k < VMA_MAX; k++)
                if (!vmas[pid][k].used) { slot = k; break; }
            uint32_t old_end = v->end;
            v->end = start;
            if (slot >= 0) {
                vmas[pid][slot].start = end;
                vmas[pid][slot].end = old_end;
                vmas[pid][slot].prot = v->prot;
                vmas[pid][slot].used = 1;
            }
        } else if (start <= v->start) {
            v->start = end;
        } else {
            v->end = start;
        }
    }
}

int vma_munmap(int pid, uint32_t addr, uint32_t len) {
    if (!owner_ok(pid) || len == 0) return -1;
    if (addr & (MM_PAGE_SIZE - 1u)) return -1;
    uint32_t pages = round_up_page(len);
    if (addr < USER_HIGH_BASE || addr + pages > USER_HIGH_LIMIT ||
        addr + pages < addr)
        return -1;
    vma_drop_range(pid, addr, addr + pages);
    return 0;
}

static int vma_add_raw(int pid, uint32_t start, uint32_t end, int prot) {
    for (int i = 0; i < VMA_MAX; i++) {
        if (vmas[pid][i].used) continue;
        vmas[pid][i].start = start;
        vmas[pid][i].end = end;
        vmas[pid][i].prot = prot;
        vmas[pid][i].used = 1;
        return 0;
    }
    return -1;
}

int vma_mprotect(int pid, uint32_t addr, uint32_t len, int prot) {
    if (!owner_ok(pid) || len == 0) return -1;
    if (addr & (MM_PAGE_SIZE - 1u)) return -1;
    if (prot < 0 || (prot & ~(VMA_PROT_READ | VMA_PROT_WRITE | VMA_PROT_EXEC)))
        return -1;
    uint32_t pages = round_up_page(len);
    uint32_t end = addr + pages;
    if (addr < USER_HIGH_BASE || end > USER_HIGH_LIMIT || end < addr) return -1;

    /* Snapshot + rebuild: split every overlapping VMA into left(old) /
     * middle(new prot) / right(old).  This handles prefix, suffix and
     * middle ranges uniformly instead of accidentally dropping a segment. */
    vma_t tmp[VMA_MAX];
    for (int i = 0; i < VMA_MAX; i++) tmp[i] = vmas[pid][i];
    for (int i = 0; i < VMA_MAX; i++) vmas[pid][i].used = 0;

    for (int i = 0; i < VMA_MAX; i++) {
        vma_t v = tmp[i];
        if (!v.used) continue;
        if (end <= v.start || addr >= v.end) {
            vma_add_raw(pid, v.start, v.end, v.prot);
            continue;
        }
        uint32_t os = addr > v.start ? addr : v.start;
        uint32_t oe = end < v.end ? end : v.end;
        if (v.start < os) vma_add_raw(pid, v.start, os, v.prot);
        vma_add_raw(pid, os, oe, prot);
        if (oe < v.end) vma_add_raw(pid, oe, v.end, v.prot);
    }
    /* Update present PTEs in the requested range; not-yet-faulted pages
     * will get the new protection from the rebuilt VMA on first touch. */
    proc_protect_user_range(pid, addr, end, (prot & VMA_PROT_WRITE) != 0);
    return 0;
}

int vma_fault(int pid, uint32_t cr2, uint32_t err) {
    if (!owner_ok(pid)) return 0;
    if (cr2 < USER_HIGH_BASE || cr2 >= USER_HIGH_LIMIT) return 0;
    /* A present-page fault (err bit 0) is a protection violation: COW was
     * already handled before us, anything else must kill the process. */
    if (err & 1u) return 0;

    uint32_t page = cr2 & ~(MM_PAGE_SIZE - 1u);
    for (int i = 0; i < VMA_MAX; i++) {
        vma_t *v = &vmas[pid][i];
        if (!v->used || page < v->start || page >= v->end) continue;
        if (!(v->prot & (VMA_PROT_READ | VMA_PROT_WRITE))) return 0;
        return proc_map_user_page(pid, page, (v->prot & VMA_PROT_WRITE) != 0) == 0;
    }
    return 0;
}
