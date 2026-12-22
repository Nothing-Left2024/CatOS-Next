#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

/* S0 acceptance probe: drive the Linux syscall gateway through ce_syscall.
 * Verifies write(4), getpid(20), and that an unknown number returns -ENOSYS.
 */
__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    catos_api_t *api = CE_API();
    (void)argc; (void)argv;

    api->write("[syscall_probe] Linux ABI gateway\n");

    uint32_t a[6];

    /* write(1, "HELLO_LINUX_ABI\n", 16) */
    const char msg[] = "HELLO_LINUX_ABI\n";
    a[0] = 1; a[1] = (uint32_t)(uintptr_t)msg; a[2] = sizeof(msg) - 1;
    int r = api->ce_syscall(4, a);   /* __NR_write */
    api->write("write ret=");
    api->print_int(r);
    api->write("\n");

    /* getpid() */
    a[0] = 0;
    int pid = api->ce_syscall(20, a); /* __NR_getpid */
    api->write("getpid=");
    api->print_int(pid);
    api->write("\n");

    /* socketcall(102) subcall 20 = CATOS_HTTPS_GET: pass NULL url ->
     * -EINVAL (-22).  Proves the T4 gateway is wired (not -ENOSYS). */
    a[0] = 20; a[1] = 0; a[2] = 0; a[3] = 0;
    int sc = api->ce_syscall(102, a);
    api->write("socketcall20=");
    api->print_int(sc);
    api->write(" (expect -22)\n");

    /* unknown syscall -> -38 (ENOSYS) */
    a[0] = 0;
    int u = api->ce_syscall(0x3fff, a);
    api->write("unknown=");
    api->print_int(u);
    api->write(" (expect -38)\n");

    api->write("[syscall_probe] done\n");
    return 0;
}
