/* cdeclose.ce - regression test for "closing a hosted program kills the host".
 *
 * It plays the desktop's role: enter CDE, attach a guest surface, start a
 * guest program as a job, then close the host window (exactly what clicking
 * the X does).  Before the fix, cde_poll_event() handed CDE_EVT_QUIT to the
 * host as well, so the desktop set quit=1 and exited, leaving guest_mode
 * behind and making the system look frozen.
 *
 * PASS = host keeps dispatching after the close and reaps the guest.
 */
#include "ce_abi.h"
#include "cde.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

void __chkstk_ms(void) { }

static void say(catos_api_t *api, const char *s) { api->write(s); }

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();

    if (!api->cde_enter("cdeclose test")) {
        say(api, "[cdeclose] SKIP: cannot enter CDE\n");
        return 0;
    }

    int host = api->cde_guest_begin(318, 167, "cdeclose");
    if (host < 0) {
        api->cde_exit();
        say(api, "[cdeclose] FAIL: guest_begin rejected\n");
        return 2;
    }

    int job = api->cde_job_start("/bin", "/bin/forktest.ce", "");
    if (job <= 0) {
        api->cde_guest_end();
        api->cde_exit();
        say(api, "[cdeclose] FAIL: job_start rejected\n");
        return 3;
    }

    /* let the guest actually get going before the user "clicks the X" */
    {
        uint32_t t0 = api->ticks();
        while (api->ticks() - t0 < 15) { }
    }

    api->cde_win_close(host);            /* the X button path */

    int quit_early = 0, done = 0;
    uint32_t t0 = api->ticks();
    while (api->ticks() - t0 < 400) {    /* up to 4 s */
        cde_event_t ev;
        if (api->cde_poll_event(&ev)) {
            if (ev.type == CDE_EVT_QUIT) { quit_early = 1; break; }
        }
        if (api->cde_job_state(job) != 0) { done = 1; break; }
    }

    api->cde_job_close(job);
    api->cde_guest_end();
    api->cde_exit();

    if (quit_early) {
        say(api, "[cdeclose] FAIL: host received QUIT on guest close\n");
        return 4;
    }
    if (!done) {
        say(api, "[cdeclose] FAIL: guest job never finished\n");
        return 5;
    }
    say(api, "[cdeclose] PASS: host survived, guest reaped\n");
    return 0;
}
