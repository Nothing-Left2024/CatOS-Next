/* host_test_stack.c - host harness that runs tool_cc on a dedicated 8 KiB
 * stack thread, mirroring the real CE_STACK_SIZE=8192 environment.  A stack
 * overflow shows up as a hard access violation (non-zero/abnormal exit),
 * unlike the main-thread large-stack build which masks it.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <windows.h>
#include "../ce_abi.h"
#include "obj.h"

static void *h_alloc(uint32_t n) { return malloc(n ? n : 1); }
static void h_free(void *p) { free(p); }
static int h_fsize(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fclose(f);
    return (int)n;
}
static int h_cat(const char *p, char *buf, int max) {
    FILE *f = fopen(p, "rb");
    if (!f) return -1;
    size_t n = fread(buf, 1, (size_t)max, f); fclose(f);
    return (int)n;
}
static int h_save(const char *p, const char *d, uint32_t n) {
    FILE *f = fopen(p, "wb");
    if (!f) return -1;
    fwrite(d, 1, n, f); fclose(f);
    return 0;
}
static void h_write(const char *s) { fputs(s, stdout); fflush(stdout); }
static void h_print_int(int v) { printf("%d", v); fflush(stdout); }

catos_api_t *__ce_api;

static void h_init_api(void) {
    static catos_api_t api;
    memset(&api, 0, sizeof(api));
    api.alloc = h_alloc; api.free = h_free;
    api.fsize = h_fsize; api.cat = h_cat; api.save = h_save;
    api.write = h_write; api.print_int = h_print_int;
    __ce_api = &api;
}

int tool_cc(const char *in, const char *out);

typedef struct { const char *in; const char *out; int rc; } job_t;

static DWORD WINAPI worker(void *arg) {
    job_t *j = (job_t *)arg;
    j->rc = tool_cc(j->in, j->out);
    return 0;
}

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    h_init_api();
    if (argc < 4 || strcmp(argv[1], "cc") != 0) {
        fprintf(stderr, "usage: host_test_stack cc in.c out.s\n");
        return 2;
    }
    job_t job;
    job.in = argv[2]; job.out = argv[3]; job.rc = -999;
    /* 8 KiB stack, exactly like CE_STACK_SIZE */
    HANDLE h = CreateThread(NULL, 8192, worker, &job, 0, NULL);
    if (!h) { fprintf(stderr, "CreateThread failed\n"); return 3; }
    WaitForSingleObject(h, 20000);
    DWORD code = 0;
    GetExitCodeThread(h, &code);
    CloseHandle(h);
    fprintf(stderr, "[worker thread exit code=%d tool_cc rc=%d]\n", code, job.rc);
    return job.rc < 0 ? 1 : job.rc;
}
