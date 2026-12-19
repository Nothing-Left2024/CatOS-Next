"""A7: surface arena = one 32 MiB physically contiguous block.

Adds pfa_alloc_contig() to mm.c and a small surface.c that reserves the
arena at boot.  The compositor (Phase C) will allocate window surfaces
from here.
"""
import io

NL = chr(10)


def read(p):
    with io.open(p, encoding='utf-8', newline='') as f:
        return f.read()


def write(p, s):
    with io.open(p, 'w', encoding='utf-8', newline='') as f:
        f.write(s)


def sep_of(s):
    return chr(13) + chr(10) if (chr(13) + chr(10)) in s else NL


# ---- 1. mm.c: pfa_alloc_contig -------------------------------------------
p = 'src/mm.c'
s = read(p)
sep = sep_of(s)

if 'pfa_alloc_contig' not in s:
    FUNC = sep.join([
        '',
        '/* Find npages consecutive free frames (plan A7).  Scans the bitmap',
        ' * linearly; for a 32 MiB arena at boot this is fast enough. */',
        'void *pfa_alloc_contig(uint32_t npages) {',
        '    if (!pfa_ok || npages == 0) return 0;',
        '    uint32_t limit = (phys_limit + MM_PAGE_SIZE - 1) >> MM_PAGE_SHIFT;',
        '    if (limit > MM_MAX_PAGES) limit = MM_MAX_PAGES;',
        '    uint32_t start = 0x100;               /* skip the low 1 MiB */',
        '    while (start + npages <= limit) {',
        '        uint32_t run = 0;',
        '        while (run < npages && !bit_get(start + run)) run++;',
        '        if (run == npages) {',
        '            for (uint32_t j = 0; j < npages; j++) bit_set(start + j);',
        '            pages_free -= npages;',
        '            pages_used += npages;',
        '            return (void *)(start << MM_PAGE_SHIFT);',
        '        }',
        '        start += run + 1;                 /* skip the used page too */',
        '    }',
        '    return 0;',
        '}',
        '',
    ])
    anchor = 'void *pfa_alloc_at(uint32_t addr) {'
    if anchor not in s:
        raise SystemExit('pfa_alloc_at not found')
    s = s.replace(anchor, FUNC + anchor, 1)
    write(p, s)
    print('mm.c: pfa_alloc_contig added')

# ---- 2. mm.h: declaration -------------------------------------------------
p = 'include/mm.h'
s = read(p)
if 'pfa_alloc_contig' not in s:
    anchor = 'void    *pfa_alloc(void);'
    if anchor not in s:
        raise SystemExit('mm.h anchor missing')
    s = s.replace(anchor, anchor + NL + 'void    *pfa_alloc_contig(uint32_t npages);   /* contiguous run */', 1)
    write(p, s)
    print('mm.h declared')

# ---- 3. src/surface.c -----------------------------------------------------
with io.open('src/surface.c', 'w', encoding='utf-8', newline='') as f:
    f.write(NL.join([
        '/* surface.c - compositor surface arena (plan A7).',
        ' *',
        ' * The kernel heap is a 16 MiB window, which cannot hold 20+ MiB of',
        ' * window surfaces.  Reserve one physically contiguous 32 MiB block',
        ' * at boot (identity mapped, so phys == virt) and carve surfaces out',
        ' * of it with a bump pointer.',
        ' */',
        '#include "surface.h"',
        '#include "mm.h"',
        '#include "klog.h"',
        '',
        'static uint8_t *arena;',
        'static uint32_t arena_size;',
        'static uint32_t arena_used;',
        '',
        'int surf_init(uint32_t want) {',
        '    while (want >= (4u << 20)) {',
        '        uint32_t pages = want >> 12;',
        '        void *p = pfa_alloc_contig(pages);',
        '        if (p) {',
        '            arena = (uint8_t *)p;',
        '            arena_size = want;',
        '            arena_used = 0;',
        '            klog_add("surf", "arena ready");',
        '            return 1;',
        '        }',
        '        want >>= 1;',
        '    }',
        '    klog_add("surf", "no arena");',
        '    return 0;',
        '}',
        '',
        'void *surf_alloc(uint32_t bytes) {',
        '    bytes = (bytes + 15u) & ~15u;',
        '    if (!arena || bytes == 0 || arena_used + bytes > arena_size) return 0;',
        '    void *p = arena + arena_used;',
        '    arena_used += bytes;',
        '    return p;',
        '}',
        '',
        'void surf_reset(void) { arena_used = 0; }',
        'uint32_t surf_total(void) { return arena_size; }',
        'uint32_t surf_used(void)  { return arena_used; }',
        '',
    ]))

# ---- 4. include/surface.h -------------------------------------------------
with io.open('include/surface.h', 'w', encoding='utf-8', newline='') as f:
    f.write(NL.join([
        '#ifndef SURFACE_H',
        '#define SURFACE_H',
        '#include <stdint.h>',
        '',
        'int  surf_init(uint32_t want_bytes);',
        'void *surf_alloc(uint32_t bytes);',
        'void surf_reset(void);',
        'uint32_t surf_total(void);',
        'uint32_t surf_used(void);',
        '',
        '#endif',
        '',
    ]))

# ---- 5. kernel.c: init the arena -----------------------------------------
p = 'src/kernel.c'
s = read(p)
if 'surf_init' not in s:
    sep = sep_of(s)
    anchor = '    (void)((int (*)(void))hpet_init)();   /* N1.1 monotonic clock (needs MMIO) */'
    if anchor not in s:
        anchor = '    hpet_init();'
    if anchor in s:
        s = s.replace(anchor, anchor + sep + '    surf_init(32u << 20);                 /* A7 surface arena */', 1)
        if '#include "surface.h"' not in s:
            s = s.replace('#include "time.h"', '#include "time.h"' + sep + '#include "surface.h"', 1)
        write(p, s)
        print('kernel.c: surf_init wired')
    else:
        print('kernel.c: hpet_init anchor missing')

# ---- 6. build.sh: add surface.c ------------------------------------------
p = 'build.sh'
s = read(p)
if 'surface.c' not in s:
    s = s.replace('src/hpet.c', 'src/hpet.c src/surface.c', 1)
    s = s.replace('build/hpet.o', 'build/hpet.o build/surface.o', 1)
    write(p, s)
    print('build.sh: surface.c added')
