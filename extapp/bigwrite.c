#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* bigwrite.ce - verify the 512-byte write cap is gone.
 *
 *   run /bin/bigwrite.ce
 *
 * Allocates an 8 KiB buffer, fills it with a pattern, saves it to the FAT32
 * volume, then reads the file size back and compares.  Before the cap was
 * removed, save() rejected anything over 512 bytes; the FAT32 writer itself
 * already handled multi-cluster files of any size.
 */
#define BIG_SIZE 8192

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    char *buf = (char *)api->alloc(BIG_SIZE);
    if (!buf) {
        api->write("bigwrite: alloc failed\n");
        return 1;
    }
    for (int i = 0; i < BIG_SIZE; i++) buf[i] = (char)(i & 0xFF);

    int rc = api->save("/bigfile.dat", buf, BIG_SIZE);
    if (rc != 0) {
        api->write("bigwrite: save FAILED\n");
        api->free(buf);
        return 1;
    }

    int got = api->fsize("/bigfile.dat");
    api->write("bigwrite: wrote "); api->print_int(BIG_SIZE);
    api->write(" bytes, file size = "); api->print_int(got);
    if (got == BIG_SIZE) api->write("  OK\n");
    else api->write("  FAIL\n");

    api->free(buf);
    return (got == BIG_SIZE) ? 0 : 1;
}
