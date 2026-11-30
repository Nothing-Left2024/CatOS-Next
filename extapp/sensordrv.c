/* sensordrv.ce - a RESIDENT driver (Phase 9d).
 *
 * Unlike cmosdrv, which does one reading and exits, this one stays alive in
 * a service loop: it claims a hardware IRQ, publishes a data channel, and
 * pushes a line to /dev/sensor every time the line fires.  That is the shape
 * a real driver has -- the kernel counts interrupts, the driver polls them.
 *
 * It runs for about five seconds and then exits on its own so the demo does
 * not leave a process behind.
 */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

void __chkstk_ms(void) { }

static void say(catos_api_t *api, const char *s) { api->write(s); }

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    if (api->drv_register("sensor", 4, 0x70, 2) != 0) {
        say(api, "[sensor] register failed\n");
        return 1;
    }
    if (api->drv_attach("sensor") != 0) {
        say(api, "[sensor] channel failed\n");
        return 2;
    }
    if (api->drv_irq_claim(1) != 0) {
        say(api, "[sensor] IRQ 1 is taken\n");
        return 3;
    }

    say(api, "[sensor] resident: irq1 claimed, /dev/sensor up\n");

    /* Run forever: a real resident driver has no exit condition, and tying
     * the demo to a tick count made it quit before anything could fire its
     * IRQ (the API's tick source is not something to depend on here). */
    for (;;) {
        int n = api->drv_irq_poll(1);
        if (n > 0) {
            char m[32];
            int o = 0;
            const char *p = "irq1 fired\n";
            while (*p) m[o++] = *p++;
            api->drv_push("sensor", m, o);
        }
        api->sleep_ticks(1);
    }

    api->drv_irq_release(1);
    return 0;
}
