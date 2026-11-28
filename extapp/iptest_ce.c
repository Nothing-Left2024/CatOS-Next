#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* iptest_ce.ce - Phase 2b: prove the appended API 2.16 fd/pipe entries are
 * reachable from ring 3, and that old slot indices still work. */
__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();
    int pass = 0, fail = 0;

    api->write("[iptest.ce] Phase 2b ABI check\n");

    /* old API still works (slot indices did not shift) */
    api->write("hello from API 2.16\n");

    /* pipe from ring 3 */
    int fds[2];
    if (api->fd_pipe(fds) != 0) {
        api->write("FAIL pipe create\n"); fail++;
    } else {
        const char *msg = "ring3pipe";
        int n = api->fd_write(fds[1], msg, 9);
        char got[16] = {0};
        int m = api->fd_read(fds[0], got, 15);
        api->write(n == 9 && m == 9 && got[0] == 'r' ?
                   "PASS pipe round-trip\n" : "FAIL pipe round-trip\n");
        if (n == 9 && m == 9 && got[0] == 'r') pass++; else fail++;
        api->fd_close(fds[0]); api->fd_close(fds[1]);
    }

    /* open a real file via fd */
    int fd = api->fd_open("/bin/add.ce");
    if (fd < 0) {
        api->write("FAIL fd open\n"); fail++;
    } else {
        char buf[16] = {0};
        int n = api->fd_read(fd, buf, 15);
        api->write(n > 0 ? "PASS fd read\n" : "FAIL fd read\n");
        if (n > 0) pass++; else fail++;
        api->fd_close(fd);
    }

    /* dup2 stdout to fd 5 and write through it */
    if (api->fd_dup2(1, 5) == 5) {
        api->fd_write(5, "PASS dup2 write\n", 16);
        pass++;
        api->fd_close(5);
    } else {
        api->write("FAIL dup2\n"); fail++;
    }

    api->write(fail == 0 ? "[iptest.ce] ALL PASS\n" : "[iptest.ce] FAILED\n");
    return fail == 0 ? 0 : 1;
}
