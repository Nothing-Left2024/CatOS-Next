/* host_dispatch.c - host harness that calls ce_main(argc, argv) exactly as
 * the kernel does, exercising tool.c's sub-command dispatch (not just the
 * tool_cc/tool_nasm/tool_ld entry points).  All API slots are stubbed.
 *
 * usage:
 *   host_dispatch.exe gcc in.c out.s     (explicit sub-command, like `run`)
 *   host_dispatch.exe in.c out.s         (shortcut, like shell `gcc in out`)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "../ce_abi.h"
#include "obj.h"

static void *h_alloc(uint32_t n) { return malloc(n ? n : 1); }
static void h_free(void *p) { free(p); }
static int h_fsize(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return -1;
    fseek(f, 0, SEEK_END); long n = ftell(f); fclose(f); return (int)n;
}
static int h_cat(const char *p, char *buf, int max) {
    FILE *f = fopen(p, "rb"); if (!f) return -1;
    size_t n = fread(buf, 1, (size_t)max, f); fclose(f); return (int)n;
}
static int h_save(const char *p, const char *d, uint32_t n) {
    FILE *f = fopen(p, "wb"); if (!f) return -1;
    fwrite(d, 1, n, f); fclose(f); return 0;
}
static void h_write(const char *s) { fputs(s, stdout); fflush(stdout); }
static void h_putc(char c) { putchar(c); fflush(stdout); }
static void h_cls(void) {}
static int h_readline(char *b, int m) { (void)b; (void)m; return 0; }
static void h_time_str(char *o) { o[0] = 0; }
static int h_fs_ready(void) { return 1; }
static int h_ls(const char *p, ce_ls_cb cb, void *u) { (void)p; (void)cb; (void)u; return 0; }
static int h_touch(const char *p) { (void)p; return 0; }
static int h_mkdir(const char *p) { (void)p; return 0; }
static void h_print_int(int v) { printf("%d", v); fflush(stdout); }
static void h_print_hex(uint32_t v) { printf("0x%x", v); fflush(stdout); }
static void h_set_fg(int c) { (void)c; }
static void h_delay(uint32_t ms) { (void)ms; }
static int h_atoi(const char *s) { return atoi(s); }
static int h_strlen(const char *s) { return s ? (int)strlen(s) : 0; }
static int h_strcmp(const char *a, const char *b) { return strcmp(a ? a : "", b ? b : ""); }
static void h_strcpy(char *d, const char *s) { if (d && s) strcpy(d, s); }
static int h_getch(void) { return -1; }
static int h_file_exists(const char *p) { return h_fsize(p) >= 0; }
static int h_net_init(void) { return 0; }
static int h_net_up(void) { return 0; }
static int h_http_get(const char *u, char *b, int m) { (void)u; (void)b; (void)m; return -1; }
static int h_net_dns(const char *h, char *o) { (void)h; (void)o; return -1; }
static int h_net_udp_send(const char *ip, int p, const char *d, int l) { (void)ip; (void)p; (void)d; (void)l; return -1; }
static int h_net_udp_recv(char *ip, int *p, char *b, int m) { (void)ip; (void)p; (void)b; (void)m; return -1; }
static int h_net_ping(const char *ip) { (void)ip; return -1; }
static void h_net_ip(char *o) { o[0] = 0; }
static int h_exec(const char *p, int a, char **v) { (void)p; (void)a; (void)v; return -1; }
static void h_exit(int code) { exit(code); }

catos_api_t *__ce_api;

static void h_init_api(void) {
    static catos_api_t api;
    memset(&api, 0, sizeof(api));
    api.write = h_write; api.putc = h_putc; api.cls = h_cls;
    api.readline = h_readline; api.time_str = h_time_str;
    api.fs_ready = h_fs_ready; api.ls = h_ls; api.touch = h_touch;
    api.mkdir = h_mkdir; api.cat = h_cat; api.save = h_save;
    api.alloc = h_alloc; api.free = h_free; api.exit = h_exit;
    api.print_int = h_print_int; api.print_hex = h_print_hex;
    api.set_fg = h_set_fg; api.delay = h_delay;
    api.atoi = h_atoi; api.strlen = h_strlen; api.strcmp = h_strcmp;
    api.strcpy = h_strcpy; api.getch = h_getch;
    api.file_exists = h_file_exists; api.fsize = h_fsize;
    api.net_init = h_net_init; api.net_up = h_net_up; api.http_get = h_http_get;
    api.net_dns = h_net_dns; api.net_udp_send = h_net_udp_send;
    api.net_udp_recv = h_net_udp_recv; api.net_ping = h_net_ping;
    api.net_ip = h_net_ip; api.exec = h_exec;
    __ce_api = &api;
}

int ce_main(int argc, char **argv);

int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    setvbuf(stderr, NULL, _IONBF, 0);
    h_init_api();
    /* pass argv unchanged: argv[0]=program path, argv[1]=sub-command,
     * exactly as ce_main(argc, argv) receives them in the guest.  Drop the
     * host exe's own argv[0] so the first supplied argument becomes the
     * guest program path (argv[0]) -- matching ce_run() in the kernel. */
    int rc = ce_main(argc - 1, argv + 1);
    fprintf(stderr, "[ce_main rc=%d]\n", rc);
    return rc < 0 ? 1 : rc;
}
