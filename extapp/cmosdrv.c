/* cmosdrv.ce - example user-installable driver (Phase 9).
 *
 * Demonstrates the whole driver model in one file:
 *   1. claim a name and an IO port range with drv_register()
 *   2. use only those ports through drv_inb/drv_outb
 *   3. show that a port outside the grant is refused
 *
 * It reads the CMOS seconds register (port 0x70 index / 0x71 data), which is
 * read-only from the driver's point of view, so it cannot damage the clock.
 */
#include "ce_abi.h"
#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

void __chkstk_ms(void) { }

static void u2s(char *b, unsigned v) {
    char t[12];
    int n = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    for (int i = 0; i < n; i++) b[i] = t[n - 1 - i];
    b[n] = 0;
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();
    char num[12];

    /* Enumerate what is already there before claiming a name: this is the
     * same table `drivers` prints, reachable from a program. */
    {
        char name[24];
        int n = 0;
        while (api->drv_list(n, name, (int)sizeof(name)) == 1) n++;
        api->write("[cmos-rtc] driver table has ");
        u2s(num, (unsigned)n);
        api->write(num);
        api->write(" entries before install\n");
    }

    if (api->drv_register("cmos-rtc", 4, 0x70, 2) != 0) {
        api->write("[cmos-rtc] register FAILED (name taken, or not permitted)\n");
        return 1;
    }
    api->write("[cmos-rtc] registered as a char driver, ports 0x70..0x71\n");

    /* Read the registration back through drv_info: a driver can verify what
     * the kernel actually granted, not what it asked for. */
    {
        int kind = 0, owner = 0, base = 0, cnt = 0;
        if (api->drv_info("cmos-rtc", &kind, &owner, &base, &cnt) == 0) {
            api->write("[cmos-rtc] verified: kind=");
            u2s(num, (unsigned)kind);
            api->write(num);
            api->write(" owner_pid=");
            u2s(num, (unsigned)owner);
            api->write(num);
            api->write(" ports=");
            u2s(num, (unsigned)cnt);
            api->write(num);
            api->write("\n");
        } else {
            api->write("[cmos-rtc] FAIL: drv_info cannot see our own entry\n");
            return 2;
        }
    }

    api->drv_outb(0x70, 0x00);                 /* select the seconds register */
    int sec = api->drv_inb(0x71);

    api->write("[cmos-rtc] CMOS seconds BCD = ");
    u2s(num, (unsigned)(sec < 0 ? 0 : sec));
    api->write(num);
    api->write(sec < 0 ? "  (port read denied!)\n" : "\n");

    /* Phase 9c: publish /dev/cmos backed by a kernel ring, then push a
     * status line that `cat /dev/cmos` will read.  This is the data path
     * that a port-only driver lacks. */
    if (api->drv_attach("cmos") == 0) {
        char line[80];
        int o = 0;
        const char *pre = "cmos: seconds=";
        while (*pre) line[o++] = *pre++;
        u2s(num, (unsigned)(sec < 0 ? 0 : sec));
        for (int i = 0; num[i]; i++) line[o++] = num[i];
        line[o++] = '\n';
        api->drv_push("cmos", line, o);
        api->write("[cmos-rtc] data channel /dev/cmos published\n");
    } else {
        api->write("[cmos-rtc] WARN: cannot publish /dev/cmos\n");
    }

    /* A port outside the grant must be refused: this is the model's whole
     * safety story, so the demo checks it every run. */
    int bad = api->drv_inb(0x80);
    api->write(bad < 0 ? "[cmos-rtc] unclaimed port 0x80 correctly denied\n"
                       : "[cmos-rtc] LEAK: unclaimed port 0x80 was allowed\n");
    return 0;
}
