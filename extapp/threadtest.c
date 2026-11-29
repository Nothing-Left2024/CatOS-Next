/* threadtest.ce - Phase 10 acceptance: user threads share one address space.
 *
 * Four threads are created and each one:
 *   - writes its own slot of a global array (visible only if the address
 *     space really is shared),
 *   - records the address of a local variable (distinct values prove each
 *     thread got its own stack).
 *
 * The main thread joins all four and checks both properties, so a broken
 * implementation fails loudly instead of "looking parallel".
 */
#include "ce_abi.h"

catos_api_t *__ce_api __attribute__((section(".ce_api"))) = (catos_api_t *)0;

void __chkstk_ms(void) { }

#define NTH 4

static volatile int      marks[8];
static volatile unsigned stack_addrs[8];

static void u2s(char *b, unsigned v) {
    char t[12];
    int n = 0;
    if (!v) t[n++] = '0';
    while (v) { t[n++] = (char)('0' + v % 10); v /= 10; }
    for (int i = 0; i < n; i++) b[i] = t[n - 1 - i];
    b[n] = 0;
}

static void worker(void *arg) {
    int id = (int)arg;
    int local = id * 7;                 /* deliberate: lives on this stack */
    stack_addrs[id] = (unsigned)&local;
    marks[id] = 1000 + id;              /* deliberate: lives in the globals */
    for (volatile int i = 0; i < 200000; i++) { }   /* overlap in time */
}

__attribute__((section(".text.ce_entry")))
int ce_main(int argc, char **argv) {
    (void)argc; (void)argv;
    catos_api_t *api = CE_API();
    int tid[NTH];
    char num[12];

    for (int i = 0; i < NTH; i++) {
        tid[i] = api->thread_create((void *)worker, (void *)(i + 1));
        if (tid[i] <= 0) {
            api->write("[thread] FAIL: thread_create returned ");
            u2s(num, (unsigned)(-tid[i]));
            api->write(num);
            api->write("\n");
            return 2;
        }
    }
    api->write("[thread] created 4 threads, joining...\n");

    for (int i = 0; i < NTH; i++)
        api->thread_join(tid[i]);

    int shared_ok = 1, stack_ok = 1;
    for (int i = 1; i <= NTH; i++)
        if (marks[i] != 1000 + i) shared_ok = 0;
    for (int i = 1; i <= NTH; i++)
        for (int j = i + 1; j <= NTH; j++)
            if (stack_addrs[i] == stack_addrs[j]) stack_ok = 0;

    if (!shared_ok) {
        api->write("[thread] FAIL: globals not shared across threads\n");
        return 3;
    }
    if (!stack_ok) {
        api->write("[thread] FAIL: two threads shared a stack\n");
        return 4;
    }

    api->write("[thread] PASS: 4 threads, shared globals, separate stacks\n");
    api->write("[thread] stack addresses: 0x");
    {
        char hx[9];
        unsigned v = stack_addrs[1];
        for (int i = 7; i >= 0; i--) {
            int d = (int)((v >> (i * 4)) & 0xF);
            hx[7 - i] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        }
        hx[8] = 0;
        api->write(hx);
    }
    api->write(" vs 0x");
    {
        char hx[9];
        unsigned v = stack_addrs[NTH];
        for (int i = 7; i >= 0; i--) {
            int d = (int)((v >> (i * 4)) & 0xF);
            hx[7 - i] = (char)(d < 10 ? '0' + d : 'a' + d - 10);
        }
        hx[8] = 0;
        api->write(hx);
    }
    api->write("\n");
    return 0;
}
