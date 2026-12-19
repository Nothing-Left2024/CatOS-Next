/* mm.c - physical page allocator + kernel heap.
 *
 * The page allocator is a bitmap over [0, MM_MAX_PHYS): one bit per 4 KiB
 * frame, 1 = used.  GRUB's multiboot memory map tells us which ranges are
 * real RAM; everything else (holes, MMIO, the VGA window) is marked used
 * up-front so the allocator can never hand out a frame that does not exist.
 *
 * The kernel heap is a classic address-ordered first-fit list with
 * immediate coalescing.  It lives in a reserved 16 MiB arena at 64 MiB
 * (identity mapped, see paging.c) so the addresses it returns are stable
 * once paging is enabled.
 */

#include "mm.h"
#include "vga.h"

/* ------------------------------------------------------------------ */
/* tiny freestanding helpers                                          */
/* ------------------------------------------------------------------ */

static void heap_place(void);
static uint32_t heap_base_addr = KHEAP_BASE;
static uint32_t heap_cap       = KHEAP_SIZE;   /* 0 = heap disabled */

static void mem_set(void *d, uint8_t v, uint32_t n) {
    uint8_t *p = (uint8_t *)d;
    while (n--) *p++ = v;
}

static void mem_copy(void *d, const void *s, uint32_t n) {
    uint8_t *dp = (uint8_t *)d;
    const uint8_t *sp = (const uint8_t *)s;
    while (n--) *dp++ = *sp++;
}

static void put_hex(uint32_t v) {
    static const char *hex = "0123456789abcdef";
    for (int i = 28; i >= 0; i -= 4) vga_putc(hex[(v >> i) & 0xF]);
}

/* ------------------------------------------------------------------ */
/* multiboot structures                                               */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t flags;
    uint32_t mem_lower;
    uint32_t mem_upper;
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count;
    uint32_t mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length;
    uint32_t mmap_addr;
    uint32_t drives_length;
    uint32_t drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
    uint32_t apm_table;
    uint32_t vbe_control_info;
    uint32_t vbe_mode_info;
    uint16_t vbe_mode;
    uint16_t vbe_interface_seg;
    uint16_t vbe_interface_off;
    uint16_t vbe_interface_len;
} mb_info_t;

typedef struct {
    uint32_t size;         /* size of this entry, excluding this field */
    uint64_t base;
    uint64_t len;
    uint32_t type;         /* 1 = available RAM */
} __attribute__((packed)) mb_mmap_t;

/* ------------------------------------------------------------------ */
/* page allocator state                                               */
/* ------------------------------------------------------------------ */

#define BMAP_WORDS (MM_MAX_PAGES / 32u)

static uint32_t bmap[BMAP_WORDS];
static uint32_t pages_total;        /* usable frames (type 1) */
static uint32_t pages_free;
static uint32_t pages_used;
static uint32_t phys_limit;         /* end of the highest usable range */
static int      pfa_ok;
static uint32_t scan_hint;          /* first page worth scanning */

extern uint8_t load_end[];          /* end of the loaded kernel image */

static inline void bit_set(uint32_t p) { bmap[p >> 5] |=  (1u << (p & 31)); }
static inline void bit_clr(uint32_t p) { bmap[p >> 5] &= ~(1u << (p & 31)); }
static inline int  bit_get(uint32_t p) { return (bmap[p >> 5] >> (p & 31)) & 1u; }

/* Mark [addr, addr+len) used without touching the counters (boot-time
 * reservations happen before pages_total is finalised). */
static void mark_used_raw(uint32_t addr, uint32_t len) {
    uint32_t first = addr >> MM_PAGE_SHIFT;
    uint32_t last  = (addr + len + MM_PAGE_SIZE - 1u) >> MM_PAGE_SHIFT;
    if (last > MM_MAX_PAGES) last = MM_MAX_PAGES;
    for (uint32_t p = first; p < last; p++) bit_set(p);
}

void mm_init(uint32_t mb_info_addr) {
    /* everything starts used: only explicit type-1 ranges are released */
    for (uint32_t i = 0; i < BMAP_WORDS; i++) bmap[i] = 0xFFFFFFFFu;
    pages_total = 0;
    phys_limit  = 0;
    scan_hint   = 1u << (20 - MM_PAGE_SHIFT);   /* 1 MiB */

    mb_info_t *mb = (mb_info_t *)mb_info_addr;
    uint32_t map_addr = 0, map_len = 0;
    if (mb && (mb->flags & (1u << 6))) {
        map_addr = mb->mmap_addr;
        map_len  = mb->mmap_length;
    }

    if (map_addr && map_len) {
        uint32_t off = 0;
        while (off + sizeof(mb_mmap_t) <= map_len) {
            mb_mmap_t *e = (mb_mmap_t *)(map_addr + off);
            if (e->size < 20) break;
            uint64_t base = e->base;
            uint64_t len  = e->len;
            if (e->type == 1 && len) {
                uint64_t end = base + len;
                if (end > MM_MAX_PHYS) end = MM_MAX_PHYS;
                if (base < MM_MAX_PHYS && end > base) {
                    uint32_t first = (uint32_t)(base >> MM_PAGE_SHIFT);
                    uint32_t last  = (uint32_t)((end + MM_PAGE_SIZE - 1) >> MM_PAGE_SHIFT);
                    if (last > MM_MAX_PAGES) last = MM_MAX_PAGES;
                    for (uint32_t p = first; p < last; p++) {
                        if (bit_get(p)) { bit_clr(p); pages_total++; }
                    }
                    if (end > phys_limit) phys_limit = (uint32_t)end;
                }
            }
            off += e->size + 4u;
        }
    } else if (mb && (mb->flags & 1u)) {
        /* no mmap: trust mem_upper (KB above 1 MiB) */
        uint64_t end = 0x100000ull + (uint64_t)mb->mem_upper * 1024ull;
        if (end > MM_MAX_PHYS) end = MM_MAX_PHYS;
        uint32_t first = 1u << (20 - MM_PAGE_SHIFT);
        uint32_t last  = (uint32_t)(end >> MM_PAGE_SHIFT);
        for (uint32_t p = first; p < last; p++) { bit_clr(p); pages_total++; }
        phys_limit = (uint32_t)end;
    }

    /* ---- permanent reservations -------------------------------------
     * 0..1 MiB : BIOS, EBDA, VGA, the multiboot info block itself.
     * kernel   : 16 MiB .. load_end (the flat image including .bss).
     * heap     : 64 MiB .. 96 KiB later (KHEAP_SIZE).
     * CE area  : 32 MiB .. 36 MiB (ring-0 CE image + scratch).          */
    mark_used_raw(0, 0x100000u);
    {
        uint32_t kend = (uint32_t)load_end;
        if (kend < 0x1000000u) kend = 0x1000000u;
        mark_used_raw(0x1000000u, kend - 0x1000000u + MM_PAGE_SIZE);
    }
    mark_used_raw(0x2000000u, 0x400000u);            /* CE_LOAD_BASE + 4 MiB */
    heap_place();
    if (heap_cap) mark_used_raw(heap_base_addr, heap_cap);

    pages_free = 0;
    pages_used = 0;
    for (uint32_t p = 0; p < MM_MAX_PAGES; p++) {
        if (bit_get(p)) pages_used++; else pages_free++;
    }
    /* holes above phys_limit are permanently "used" but were counted with
     * the reserved set above; recompute honestly over the real range */
    pages_used = 0; pages_free = 0;
    uint32_t limit_pages = (phys_limit + MM_PAGE_SIZE - 1) >> MM_PAGE_SHIFT;
    if (limit_pages > MM_MAX_PAGES) limit_pages = MM_MAX_PAGES;
    for (uint32_t p = 0; p < limit_pages; p++) {
        if (bit_get(p)) pages_used++; else pages_free++;
    }
    pfa_ok = 1;
}

int pfa_ready(void) { return pfa_ok; }


/* Find npages consecutive free frames (plan A7).  Scans the bitmap
 * linearly; for a 32 MiB arena at boot this is fast enough. */
void *pfa_alloc_contig(uint32_t npages) {
    if (!pfa_ok || npages == 0) return 0;
    uint32_t limit = (phys_limit + MM_PAGE_SIZE - 1) >> MM_PAGE_SHIFT;
    if (limit > MM_MAX_PAGES) limit = MM_MAX_PAGES;
    uint32_t start = 0x100;               /* skip the low 1 MiB */
    while (start + npages <= limit) {
        uint32_t run = 0;
        while (run < npages && !bit_get(start + run)) run++;
        if (run == npages) {
            for (uint32_t j = 0; j < npages; j++) bit_set(start + j);
            pages_free -= npages;
            pages_used += npages;
            return (void *)(start << MM_PAGE_SHIFT);
        }
        start += run + 1;                 /* skip the used page too */
    }
    return 0;
}
void *pfa_alloc_at(uint32_t addr) {
    if (addr & (MM_PAGE_SIZE - 1)) return 0;
    uint32_t p = addr >> MM_PAGE_SHIFT;
    if (p == 0 || p >= MM_MAX_PAGES) return 0;
    if (addr >= phys_limit) return 0;
    if (bit_get(p)) return 0;                     /* reserved or already taken */
    bit_set(p);
    pages_free--; pages_used++;
    if (p < scan_hint) scan_hint = p;
    return (void *)addr;
}

void *pfa_alloc(void) {
    if (!pfa_ok) return 0;
    uint32_t limit = (phys_limit + MM_PAGE_SIZE - 1) >> MM_PAGE_SHIFT;
    if (limit > MM_MAX_PAGES) limit = MM_MAX_PAGES;
    for (uint32_t p = scan_hint; p < limit; p++) {
        if (!bit_get(p)) {
            bit_set(p);
            pages_free--; pages_used++;
            scan_hint = p + 1;
            return (void *)(p << MM_PAGE_SHIFT);
        }
    }
    for (uint32_t p = 1; p < scan_hint && p < limit; p++) {
        if (!bit_get(p)) {
            bit_set(p);
            pages_free--; pages_used++;
            scan_hint = p + 1;
            return (void *)(p << MM_PAGE_SHIFT);
        }
    }
    return 0;
}

void *pfa_alloc0(void) {
    void *p = pfa_alloc();
    if (p) mem_set(p, 0, MM_PAGE_SIZE);
    return p;
}

int pfa_free(void *addr) {
    uint32_t a = (uint32_t)addr;
    if (a & (MM_PAGE_SIZE - 1)) return -1;
    uint32_t p = a >> MM_PAGE_SHIFT;
    if (p == 0 || p >= MM_MAX_PAGES) return -1;
    if (!bit_get(p)) return -1;                    /* double free */
    if (a < 0x100000u) return -1;                  /* never free low memory */
    if (a >= 0x1000000u && a < (uint32_t)load_end + MM_PAGE_SIZE) return -1;
    if (a >= 0x2000000u && a < 0x2400000u) return -1;
    if (a >= KHEAP_BASE && a < KHEAP_BASE + KHEAP_SIZE) return -1;
    if (a >= phys_limit) return -1;
    bit_clr(p);
    pages_used--; pages_free++;
    if (p < scan_hint) scan_hint = p;
    return 0;
}

int pfa_reserve(uint32_t addr, uint32_t len) {
    if (!len) return 0;
    uint32_t first = addr >> MM_PAGE_SHIFT;
    uint32_t last  = (addr + len + MM_PAGE_SIZE - 1u) >> MM_PAGE_SHIFT;
    if (last > MM_MAX_PAGES) last = MM_MAX_PAGES;
    for (uint32_t p = first; p < last; p++) {
        if (!bit_get(p)) { bit_set(p); pages_free--; pages_used++; }
    }
    return 0;
}

int pfa_is_free(uint32_t addr) {
    uint32_t p = addr >> MM_PAGE_SHIFT;
    if (p >= MM_MAX_PAGES) return 0;
    return !bit_get(p);
}

uint32_t pfa_total_pages(void) { return pages_total; }
uint32_t pfa_free_pages(void)  { return pages_free; }
uint32_t pfa_used_pages(void)  { return pages_used; }
uint32_t pfa_max_addr(void)    { return phys_limit; }

/* ------------------------------------------------------------------ */
/* kernel heap                                                        */
/* ------------------------------------------------------------------ */

#define KBLK_MAGIC_FREE 0x46524545u   /* 'FREE' */
#define KBLK_MAGIC_USED 0x55534544u   /* 'USED' */

typedef struct kblk {
    uint32_t      size;        /* payload bytes */
    uint32_t      magic;       /* FREE / USED */
    struct kblk  *next;        /* address-ordered free list */
    struct kblk  *prev;
    uint32_t      pad;         /* keep the header 20 -> 20, align payload */
} kblk_t;

#define KBLK_HDR 20u

static kblk_t  *heap_head;      /* first block in the arena */

/* Pick an arena that is really backed by RAM.
 *
 * A fixed 64 MiB..80 MiB window only works when the machine has >80 MiB.
 * GRUB happily boots CatOS in a 48 MiB VM, and then every kmalloc() would
 * touch an unmapped page.  Preferred placement stays at 64 MiB; when the
 * RAM ends earlier the arena moves to the first 4 MiB boundary above the
 * kernel image and the CE window, and shrinks to whatever is left. */
static void heap_place(void) {
    uint32_t kend = (uint32_t)load_end + MM_PAGE_SIZE;
    kend = (kend + 0x3FFFFFu) & ~0x3FFFFFu;       /* 4 MiB aligned */
    if (kend < 0x100000u) kend = 0x100000u;

    uint32_t lo = 0x2400000u;                     /* CE_LOAD_BASE + 4 MiB */
    if (kend > lo) lo = kend;

    /* Candidate 1: the classic 64 MiB window.
     * Candidate 2: above the kernel image and the CE window.
     * Candidate 3: between the kernel image and the CE window (tiny VMs;
     *              ring-0 CE loading cannot be used there, but ring 3 lives
     *              in a per-process mapping and works fine). */
    uint32_t cands[3] = { KHEAP_BASE, lo, kend };
    uint32_t base = 0, size = 0;
    for (int i = 0; i < 3; i++) {
        uint32_t b = cands[i];
        if (i == 0 && b < lo) b = lo;
        if (phys_limit <= b) continue;
        uint32_t avail = (phys_limit - b) & ~0xFFFu;
        if (avail > KHEAP_SIZE) avail = KHEAP_SIZE;
        if (avail >= (1u << 20)) { base = b; size = avail; break; }
    }
    heap_base_addr = base;
    heap_cap       = size;                        /* 0 = heap disabled */
}
static uint32_t heap_used;
static uint32_t heap_peak;
static uint32_t heap_allocs;
static uint32_t heap_frees;
static uint32_t heap_fails;

void kheap_init(void) {
    heap_used = heap_peak = heap_allocs = heap_frees = heap_fails = 0;
    heap_head = 0;
    if (heap_cap < KBLK_HDR + 64u) return;        /* no usable arena */
    uint8_t *base = (uint8_t *)heap_base_addr;
    heap_head = (kblk_t *)base;
    heap_head->size  = heap_cap - KBLK_HDR;
    heap_head->magic = KBLK_MAGIC_FREE;
    heap_head->next  = 0;
    heap_head->prev  = 0;
}

void *kmalloc(uint32_t size) {
    if (!size) size = 1;
    size = (size + 7u) & ~7u;
    if (!heap_head || size > heap_cap - KBLK_HDR) { heap_fails++; return 0; }

    kblk_t *best = 0;
    for (kblk_t *b = heap_head; b; b = b->next) {
        if (b->magic != KBLK_MAGIC_FREE) continue;   /* defensive */
        if (b->size >= size) { best = b; break; }    /* address-ordered first fit */
    }
    if (!best) { heap_fails++; return 0; }

    /* carve the tail off first so the free list stays valid */
    if (best->size >= size + KBLK_HDR + 16u) {
        kblk_t *rest = (kblk_t *)((uint8_t *)best + KBLK_HDR + size);
        rest->size  = best->size - size - KBLK_HDR;
        rest->magic = KBLK_MAGIC_FREE;
        rest->next  = best->next;
        rest->prev  = best->prev;
        if (rest->next) rest->next->prev = rest;
        if (rest->prev) rest->prev->next = rest;
        else            heap_head = rest;
        best->size  = size;
        best->next  = 0;
        best->prev  = 0;
    } else {
        /* use the whole block: unlink it from the free list */
        if (best->prev) best->prev->next = best->next;
        else            heap_head = best->next;
        if (best->next) best->next->prev = best->prev;
        best->next = 0;
        best->prev = 0;
    }
    best->magic = KBLK_MAGIC_USED;
    heap_used += best->size;
    heap_allocs++;
    if (heap_used > heap_peak) heap_peak = heap_used;
    return (uint8_t *)best + KBLK_HDR;
}

void *kzalloc(uint32_t size) {
    void *p = kmalloc(size);
    if (p) mem_set(p, 0, size);
    return p;
}

void *krealloc(void *p, uint32_t size) {
    if (!p) return kmalloc(size);
    if (!size) { kfree(p); return 0; }
    kblk_t *b = (kblk_t *)((uint8_t *)p - KBLK_HDR);
    if (b->magic != KBLK_MAGIC_USED) return 0;
    uint32_t old = b->size;
    if (old >= size) return p;
    void *n = kmalloc(size);
    if (!n) return 0;
    mem_copy(n, p, old);
    kfree(p);
    return n;
}

/* insert a just-freed block into the address-ordered free list */
static void freelist_insert(kblk_t *b) {
    kblk_t *prev = 0;
    kblk_t *cur  = heap_head;
    while (cur && (uint32_t)cur < (uint32_t)b) { prev = cur; cur = cur->next; }
    b->prev = prev;
    b->next = cur;
    if (prev) prev->next = b; else heap_head = b;
    if (cur) cur->prev = b;
}

void kfree(void *p) {
    if (!p) return;
    kblk_t *b = (kblk_t *)((uint8_t *)p - KBLK_HDR);
    uint32_t a = (uint32_t)b;
    if (a < heap_base_addr || a >= heap_base_addr + heap_cap) return;
    if (b->magic != KBLK_MAGIC_USED) return;         /* double free / bad ptr */
    b->magic = KBLK_MAGIC_FREE;
    heap_used -= b->size;
    heap_frees++;
    freelist_insert(b);

    /* coalesce with the next block */
    if (b->next && (uint8_t *)b + KBLK_HDR + b->size == (uint8_t *)b->next &&
        b->next->magic == KBLK_MAGIC_FREE) {
        kblk_t *n = b->next;
        b->size += KBLK_HDR + n->size;
        b->next = n->next;
        if (n->next) n->next->prev = b;
    }
    /* coalesce with the previous block */
    if (b->prev && (uint8_t *)b->prev + KBLK_HDR + b->prev->size == (uint8_t *)b &&
        b->prev->magic == KBLK_MAGIC_FREE) {
        kblk_t *pv = b->prev;
        pv->size += KBLK_HDR + b->size;
        pv->next = b->next;
        if (b->next) b->next->prev = pv;
    }
}

int kheap_walk(void) {
    if (!heap_head) return 0;
    uint32_t a = heap_base_addr;
    kblk_t *f = heap_head;
    while (a < heap_base_addr + heap_cap) {
        kblk_t *b = (kblk_t *)a;
        if (b->magic != KBLK_MAGIC_FREE && b->magic != KBLK_MAGIC_USED) return -1;
        if (b->size > heap_cap) return -1;
        if (b->magic == KBLK_MAGIC_FREE) {
            if (f != b) return -1;                   /* free list out of sync */
            f = f->next;
        }
        a += KBLK_HDR + b->size;
    }
    if (a != heap_base_addr + heap_cap) return -1;
    if (f != 0) return -1;
    return 0;
}

uint32_t kheap_fragments(void) {
    uint32_t n = 0;
    for (kblk_t *b = heap_head; b; b = b->next) n++;
    return n;
}

uint32_t kheap_used(void)        { return heap_used; }
uint32_t kheap_peak(void)        { return heap_peak; }
uint32_t kheap_base(void)        { return heap_base_addr; }
uint32_t kheap_arena(void)       { return heap_cap; }
uint32_t kheap_alloc_count(void) { return heap_allocs; }
uint32_t kheap_free_count(void)  { return heap_frees; }
uint32_t kheap_fail_count(void)  { return heap_fails; }

/* kept to make a future split-at-init hook easy; unused today */
void mm_dbg_dump(void) {
    vga_write("pfa: total=");   put_hex(pages_total);
    vga_write(" free=");        put_hex(pages_free);
    vga_write(" used=");        put_hex(pages_used);
    vga_write(" limit=");       put_hex(phys_limit);
    vga_write("\n");
}
