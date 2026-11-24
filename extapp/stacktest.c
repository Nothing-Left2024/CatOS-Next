#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* stacktest.ce - verify the 8 KiB per-program stack cap is gone.
 *
 *   run /bin/stacktest.ce
 *
 * Two stress checks that would have overflowed the old 8 KiB stack:
 *   (a) a sizable local array in the main frame (kept under one page so the
 *       freestanding build needs no mingw stack-probe helper);
 *   (b) deep recursion, each frame holding a 64-byte local buffer, which
 *       accumulates well over 8 KiB of stack across the chain.
 * The main program now gets a 128 KiB stack, so both run to completion.
 */

#define REC_DEPTH 800

static int recurse(int n) {
    char local[64];
    for (int i = 0; i < 64; i++) local[i] = (char)(n + i);
    if (n <= 0) return local[0];
    return local[0] + recurse(n - 1);
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    /* (a) a sizable local array in the main frame, filled and summed */
    {
        char big[3000];
        for (int i = 0; i < 3000; i++) big[i] = (char)(i & 0xFF);
        int sum = 0;
        for (int i = 0; i < 3000; i++) sum += big[i];
        api->write("stacktest: 3000-byte local array sum = ");
        api->print_int(sum);
        api->write("\n");
    }

    /* (b) deep recursion, 64-byte local buffer per frame */
    int r = recurse(REC_DEPTH);
    api->write("stacktest: recursion depth ");
    api->print_int(REC_DEPTH);
    api->write(" done, value = ");
    api->print_int(r);
    api->write("\n");

    api->write("stacktest: OK (no stack overflow)\n");
    return 0;
}
