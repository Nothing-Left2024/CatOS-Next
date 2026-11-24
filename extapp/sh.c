/*
 * sh.c - the worker that lets a window run one shell command line.
 *
 * The kernel shell is not a process: shell_exec_line() runs on whoever
 * called it.  When the caller is the desktop, that means the whole GUI stops
 * until the command is done -- fatal for `format`, `ping`, or anything that
 * waits for a key.  So the desktop starts this program instead:
 *
 *     /bin/sh.ce <cwd> <command line>
 *
 * It runs the command in its own process, and api_write() diverts the output
 * into the job pipe the desktop polls.  A GUI program that calls cde_enter
 * is never sent here (the file manager opens a window for it instead), so
 * nothing here can tear the desktop down.
 */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();

    if (argc < 3) {
        api->write("sh: usage sh.ce CWD COMMAND\n");
        return 2;
    }

    static char out[4096];
    out[0] = 0;
    int n = api->sys_shell(argv[1], argv[2], out, (int)sizeof(out));
    if (n > 0) {
        out[n < (int)sizeof(out) - 1 ? n : (int)sizeof(out) - 1] = 0;
        api->write(out);
    }
    return 0;
}
