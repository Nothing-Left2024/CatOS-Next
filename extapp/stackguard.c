#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* stackguard.ce - Phase 3: recurse until the stack hits the unmapped guard
 * page.  Expected: the process is killed with a STACK OVERFLOW diagnostic on
 * COM1 while the shell survives. */
/* MinGW inserts a stack-probe call for large frames; freestanding CE has no
 * runtime, so provide a no-op. */
void __chkstk_ms(void) { }

static volatile int sink;

static int chew(int depth) {
    volatile char pad[512];
    pad[0] = (char)depth;
    pad[511] = (char)(depth >> 8);
    sink += pad[0] + pad[511];
    /* volatile sink plus a data dependency defeats tail-call optimisation */
    return chew(depth + 1) + pad[0];
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();
    api->write("stackguard: recursing into guard page...\n");
    return chew(1);
}
