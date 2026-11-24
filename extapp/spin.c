/* spin.c - a long-running CPU-bound process, used to prove preemption.
 *
 * `spawn /bin/spin.ce` returns to the prompt immediately; `ps` shows it
 * RUNNING while the shell still accepts input, and the counter keeps
 * advancing as the scheduler alternates between the two tasks.
 */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    int rounds = 20;
    (void)argc; (void)argv;
    if (argc > 1) {
        int n = api->atoi(argv[1]);
        if (n > 0) rounds = n;
    }
    api->write("spin: counting in the background\n");
    for (int i = 0; i < rounds; i++) {
        api->delay(500);
        api->print_int(i);
        api->write(" ");
    }
    api->write("\nspin: done\n");
    return 0;
}
