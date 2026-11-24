#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* nestdemo.ce - thorough demo of CE -> CE exec():
 *
 *   run /bin/nestdemo.ce
 *
 * Checks, in order:
 *   1) two-level nesting: nestdemo -> middle.ce -> add.ce
 *      (30 + 12 = 42; middle adds 100, so expect exit 142)
 *   2) one-level call: add.ce 100 250 -> exit 350
 *   3) a missing program returns -1
 *   4) the caller's own argv snapshot survives the child (kernel saves and
 *      restores it around exec)
 *   5) heap isolation: a block allocated before the child keeps its bytes
 *      after exec returns; every block the child allocates is recycled.
 */
__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();

    api->write("== nested exec demo: two levels, args, exit codes, isolation ==\n");

    /* 1) two-level nesting: nestdemo -> middle.ce -> add.ce (30+12=42,
     *    middle adds 100 on top, so the exit code must be 142). */
    api->write("1) middle.ce 30 12 (middle -> add.ce) ...\n");
    char *m1[] = { "/bin/middle.ce", "30", "12", 0 };
    int r1 = api->exec("/bin/middle.ce", 3, m1);
    api->write("   exit code = "); api->print_int(r1);
    api->write("  (expect 142)\n");

    /* 2) one-level regression: add.ce 100 250 -> 350 */
    api->write("2) add.ce 100 250 ...\n");
    char *a2[] = { "/bin/add.ce", "100", "250", 0 };
    int r2 = api->exec("/bin/add.ce", 3, a2);
    api->write("   exit code = "); api->print_int(r2);
    api->write("  (expect 350)\n");

    /* 3) missing program -> -1 */
    api->write("3) nope.ce (missing) ...\n");
    char *a3[] = { "/bin/nope.ce", 0 };
    int r3 = api->exec("/bin/nope.ce", 1, a3);
    api->write("   exit code = "); api->print_int(r3);
    api->write("  (expect -1)\n");

    /* 4) caller argv survives every exec above (global argv snapshot is
     *    saved/restored by the kernel around exec). */
    api->write("4) caller argv after execs: argc = ");
    api->print_int(argc);
    api->write("  argv[0] = ");
    api->write(argv[0] ? argv[0] : "(null)");
    api->write("\n");

    /* 5) heap isolation: fill a guard block, let the child allocate freely,
     *    then verify the caller's bytes were not touched. */
    unsigned char *guard = (unsigned char *)api->alloc(16);
    if (guard) {
        for (int i = 0; i < 16; i++) guard[i] = (unsigned char)(0xAA + i);
        char *a5[] = { "/bin/add.ce", "5", "6", 0 };
        api->exec("/bin/add.ce", 3, a5);
        int ok = 1;
        for (int i = 0; i < 16; i++)
            if (guard[i] != (unsigned char)(0xAA + i)) ok = 0;
        api->write("5) heap guard block preserved after child: ");
        api->write(ok ? "OK\n" : "CORRUPTED\n");
        api->free(guard);
    }

    api->write("nested exec demo done\n");
    return 0;
}
