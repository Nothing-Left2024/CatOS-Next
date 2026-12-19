/* surface.c - compositor surface arena (plan A7).
 *
 * The kernel heap is a 16 MiB window, which cannot hold 20+ MiB of
 * window surfaces.  Reserve one physically contiguous 32 MiB block
 * at boot (identity mapped, so phys == virt) and carve surfaces out
 * of it with a bump pointer.
 */
#include "surface.h"
#include "mm.h"
#include "klog.h"

static uint8_t *arena;
static uint32_t arena_size;
static uint32_t arena_used;

int surf_init(uint32_t want) {
    while (want >= (4u << 20)) {
        uint32_t pages = want >> 12;
        void *p = pfa_alloc_contig(pages);
        if (p) {
            arena = (uint8_t *)p;
            arena_size = want;
            arena_used = 0;
            klog_add("surf", "arena ready");
            return 1;
        }
        want >>= 1;
    }
    klog_add("surf", "no arena");
    return 0;
}

void *surf_alloc(uint32_t bytes) {
    bytes = (bytes + 15u) & ~15u;
    if (!arena || bytes == 0 || arena_used + bytes > arena_size) return 0;
    void *p = arena + arena_used;
    arena_used += bytes;
    return p;
}

void surf_reset(void) { arena_used = 0; }
uint32_t surf_total(void) { return arena_size; }
uint32_t surf_used(void)  { return arena_used; }
