#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* forktest.ce - Phase 3b: verify fork() gives parent and child isolated
 * address spaces.  Both start from the same instruction after fork();
 * each writes its own copy of a global and we check the values did not
 * bleed across. */
volatile int shared_counter = 100;

void __chkstk_ms(void) { }

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    int pid = api->fork();
    if (pid == 0) {
        /* child: change the inherited global, then exit with a marker */
        shared_counter = 777;
        api->write("[fork] child counter=");
        api->print_int(shared_counter);
        api->write("\n");
        return 7;
    }
    if (pid < 0) {
        api->write("[fork] FAILED to fork\n");
        return 1;
    }

    /* parent: wait a moment for the child to run, then verify its own copy
     * is still 100 (deep copy / write isolation). */
    api->write("[fork] parent pid=");
    api->print_int(pid);
    api->write(" counter=");
    api->print_int(shared_counter);
    api->write("\n");

    uint32_t t0 = api->ticks();
    while (api->ticks() - t0 < 20) { }     /* ~200 ms, let child run */

    if (shared_counter == 100) {
        api->write("[fork] PASS isolation\n");
        return 0;
    }
    api->write("[fork] FAIL isolation counter=");
    api->print_int(shared_counter);
    api->write("\n");
    return 1;
}
