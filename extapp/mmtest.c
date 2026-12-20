/* mmtest.ce - N3 acceptance: 1 GiB window, demand paging, mmap/munmap/
 * mprotect and a recycling user heap, all exercised from ring 3. */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

void __chkstk_ms(void) { }

static void say(catos_api_t *api, const char *s) { api->write(s); }

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    (void)argc; (void)argv;
    int fails = 0;

    /* 1. 64 MiB anonymous mapping: impossible in the old 4 MiB window. */
    const unsigned big = 64u * 1024u * 1024u;
    unsigned a = api->mmap(0, big, CE_PROT_READ | CE_PROT_WRITE, CE_MAP_ANON);
    if (!a) {
        say(api, "mmtest: FAIL mmap 64MiB\n");
        return 1;
    }
    {
        volatile unsigned *first = (volatile unsigned *)a;
        volatile unsigned *last  = (volatile unsigned *)(a + big - 4u);
        *first = 0x12345678u;
        *last  = 0x9ABCDEF0u;
        if (*first != 0x12345678u || *last != 0x9ABCDEF0u) {
            say(api, "mmtest: FAIL demand readback\n");
            fails++;
        } else {
            say(api, "mmtest: mmap 64MiB demand PASS\n");
        }
    }

    /* 2. mprotect read-only, then back to writable. */
    if (api->mprotect(a, 4096u, CE_PROT_READ) != 0) {
        say(api, "mmtest: FAIL mprotect RO\n");
        fails++;
    } else if (api->mprotect(a, 4096u, CE_PROT_READ | CE_PROT_WRITE) != 0) {
        say(api, "mmtest: FAIL mprotect RW\n");
        fails++;
    } else {
        volatile unsigned *p = (volatile unsigned *)a;
        *p = 0x55AA55AAu;
        if (*p != 0x55AA55AAu) {
            say(api, "mmtest: FAIL mprotect writeback\n");
            fails++;
        } else {
            say(api, "mmtest: mprotect PASS\n");
        }
    }

    /* 3. munmap releases the range; the same address can be mapped again. */
    if (api->munmap(a, big) != 0) {
        say(api, "mmtest: FAIL munmap\n");
        fails++;
    } else {
        unsigned b = api->mmap(a, big, CE_PROT_READ | CE_PROT_WRITE, CE_MAP_ANON);
        if (!b) {
            say(api, "mmtest: FAIL remap after munmap\n");
            fails++;
        } else {
            volatile unsigned *p = (volatile unsigned *)(b + big - 4u);
            *p = 0xCAFEBABEu;
            if (*p != 0xCAFEBABEu) {
                say(api, "mmtest: FAIL remap write\n");
                fails++;
            } else {
                say(api, "mmtest: munmap + remap PASS\n");
            }
            api->munmap(b, big);
        }
    }

    /* 4. Heap recycle: 40 rounds x 64 x 8 KiB = 20 MiB of churn inside a
     * ~3.5 MiB heap.  The old bump allocator exhausted it after ~6 rounds. */
    int heap_ok = 1;
    for (int r = 0; r < 40 && heap_ok; r++) {
        void *blk[64];
        for (int i = 0; i < 64; i++) {
            blk[i] = api->alloc(8192);
            if (!blk[i]) { heap_ok = 0; break; }
            ((volatile unsigned *)blk[i])[0] = (unsigned)(r * 100 + i);
        }
        for (int i = 0; i < 64; i++) if (blk[i]) api->free(blk[i]);
    }
    if (!heap_ok) {
        say(api, "mmtest: FAIL heap recycle exhausted\n");
        fails++;
    } else {
        say(api, "mmtest: heap recycle PASS\n");
    }

    if (fails == 0) say(api, "mmtest: ALL PASS\n");
    return fails ? 2 : 0;
}
