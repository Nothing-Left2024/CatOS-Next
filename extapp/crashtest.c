/* crashtest.c - deliberately dereference an unmapped address.
 *
 * Under v0.7 the page fault happens in ring 3, so the kernel kills only
 * this process and the shell keeps running.  `run /bin/crashtest.ce` must
 * print the fault line and then return to a working prompt.
 */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    (void)argc; (void)argv;
    api->write("crashtest: writing to 0x40000000 (kernel-only)...\n");
    *(volatile unsigned int *)0x40000000u = 0xDEADBEEF;
    api->write("crashtest: survived - isolation is BROKEN\n");
    return 1;
}
