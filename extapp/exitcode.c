/* exit with a distinctive status so the shell's reporting can be verified */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv)
{
    catos_api_t *api = CE_API();
    int code = 7;
    if (argc > 1) code = api->atoi(argv[1]);
    api->write("exitcode: returning ");
    api->print_int(code);
    api->write("\n");
    api->exit(code);
    return code;
}
