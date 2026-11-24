#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* add.ce - tiny helper program: returns a+b as its exit code.
 *
 *   run /bin/add.ce 30 12     -> exits with 42
 *
 * Used by execdemo.ce to show one CE program calling another with
 * arguments and reading back its exit code.  The exit code is the full
 * int returned by ce_main() (not truncated to 8 bits).
 */
__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    int a = 0, b = 0;
    if (argc > 1 && argv[1]) a = api->atoi(argv[1]);
    if (argc > 2 && argv[2]) b = api->atoi(argv[2]);
    return a + b;
}
