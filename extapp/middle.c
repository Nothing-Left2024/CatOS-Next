#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* middle.ce - nested-exec middle layer.
 *
 *   run /bin/middle.ce 30 12
 *
 * This program itself calls another CE program (/bin/add.ce) with the two
 * numbers it received, reads back add's exit code, and returns that code
 * plus 100 as its own exit code.  Together with nestdemo.ce it proves two
 * levels of CE -> CE exec:
 *
 *     nestdemo.ce  ->  middle.ce  ->  add.ce
 *
 * Arguments are forwarded unchanged; the child's exit code (full int, not
 * truncated to 8 bits) is read back through api->exec().
 */
__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();

    const char *x = (argc > 1 && argv[1]) ? argv[1] : "0";
    const char *y = (argc > 2 && argv[2]) ? argv[2] : "0";

    char *a[] = { "/bin/add.ce", (char *)x, (char *)y, 0 };
    int r = api->exec("/bin/add.ce", 3, a);

    /* add returns a+b; this layer adds a fixed offset on top of it. */
    return r + 100;
}
