/* hello.c - the smallest useful CatOS application.
 *
 * Build on a host:   sh extapp/build_ce.sh hello.c
 * Build in CatOS:    run /bin/gcc.ce gcc hello.c hello.asm
 * Run:               run hello
 */
#include "ce_abi.h"

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();

    api->write("hello from CatOS\n");
    api->write("  argc = ");
    api->print_int(argc);
    api->write("\n");
    for (int i = 0; i < argc; i++) {
        api->write("  argv[");
        api->print_int(i);
        api->write("] = ");
        api->write(argv[i] ? argv[i] : "(null)");
        api->write("\n");
    }
    return 0;
}
