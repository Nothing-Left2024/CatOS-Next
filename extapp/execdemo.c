#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* execdemo.ce - demonstrates api->exec(): call another CE program with
 * arguments and read back its exit code.
 *
 *   run /bin/execdemo.ce
 *
 * Steps: 1) /bin/add.ce 30 12   -> exit 42
 *        2) /bin/add.ce 100 250 -> exit 350
 *        3) /bin/calc.ce 7 * 6  -> calc prints 42, exits 0
 *        4) /bin/nope.ce        -> -1 (not found)
 */
__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    api->write("== exec demo: call another .ce, pass args, read exit code ==\n");

    api->write("1) add.ce 30 12 ...\n");
    char *a1[] = {"/bin/add.ce", "30", "12", 0};
    int r1 = api->exec("/bin/add.ce", 3, a1);
    api->write("   exit code = "); api->print_int(r1);
    api->write("  (expect 42)\n");

    api->write("2) add.ce 100 250 ...\n");
    char *a2[] = {"/bin/add.ce", "100", "250", 0};
    int r2 = api->exec("/bin/add.ce", 3, a2);
    api->write("   exit code = "); api->print_int(r2);
    api->write("  (expect 350)\n");

    api->write("3) calc.ce 7 * 6 ...\n");
    char *a3[] = {"/bin/calc.ce", "7", "*", "6", 0};
    int r3 = api->exec("/bin/calc.ce", 4, a3);
    api->write("   calc printed 42 above; exit code = "); api->print_int(r3);
    api->write("  (expect 0)\n");

    api->write("4) nope.ce (missing file) ...\n");
    char *a4[] = {"/bin/nope.ce", 0};
    int r4 = api->exec("/bin/nope.ce", 1, a4);
    api->write("   exit code = "); api->print_int(r4);
    api->write("  (expect -1)\n");

    api->write("exec demo done\n");
    return 7;                       /* this demo itself exits with 7 */
}
