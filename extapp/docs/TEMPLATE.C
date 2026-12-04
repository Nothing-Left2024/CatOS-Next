/* template.c - start here.
 *
 * Copy to myapp.c, edit, then:
 *   sh extapp/build_ce.sh myapp.c      (on a host)
 *   run myapp                          (in CatOS)
 *
 * Notes:
 *  - ce_main() must be first in the image: the .text.ce_entry section
 *    attribute makes extapp/ce.ld place it at offset 0.
 *  - API calls go through CE_API(); the kernel fills that pointer before
 *    ce_main() runs, so never cache it in a global before that.
 *  - Return 0 for success; the shell prints the value as the exit code.
 */
#include "ce_abi.h"

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();

    /* --- your program ------------------------------------------------- */
    api->write("myapp: hello\n");

    if (argc > 1) {
        api->write("first argument: ");
        api->write(argv[1]);
        api->write("\n");
    }

    /* Reading a file (returns the byte count, or <= 0 on failure):
     *
     *     static char buf[512];
     *     int n = api->cat("/etc/version", buf, sizeof(buf) - 1);
     *     if (n > 0) { buf[n] = 0; api->write(buf); }
     *
     * Writing one:
     *
     *     api->save("/home/user/out.txt", "data\n", 5);
     *
     * A windowed program calls api->cde_enter("Title") first, then uses
     * cde_win_create() / cde_win_button() / cde_poll_event().
     */
    return 0;
}
