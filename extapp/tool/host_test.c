/* host_test.c - host-side harness to exercise the in-guest toolchain
 * code (asm/ld) without booting CatOS: substitutes real libc behind the
 * CE API table.  Temporary debug file.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../ce_abi.h"
#include "obj.h"

/* ---- host implementation of the API table ---- */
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

/* pull in the tool implementation (asm.c includes common.c; ld.c too) */
int tool_asm(const char *in, const char *out);
int tool_nasm(const char *in, const char *out);
int tool_cc(const char *in, const char *out);
int tool_ld(int argc, char **argv);

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    h_init_api();
    if (argc >= 4 && strcmp(argv[1], "asm") == 0) return tool_asm(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "nasm") == 0) return tool_nasm(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "cc") == 0) return tool_cc(argv[2], argv[3]);
    if (argc >= 4 && strcmp(argv[1], "ld") == 0) {
        /* argv[2..] are inputs, last is output */
        char **a = &argv[1];
        return tool_ld(argc - 1, a);
    }
    fprintf(stderr, "usage: host_test asm in.asm out.ce | nasm in.asm out.o | ld a.o b.o out.ce\n");
    return 2;
}
