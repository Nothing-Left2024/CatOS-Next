/* tool/common.c - shared helpers for the in-guest CatOS toolchain.
 *
 * Runs as a CE application: every file access goes through the API table
 * (fsize / cat / save / alloc / free / write / print_int ...).  A single
 * tool.ce hosts three sub-commands selected by argv[1]:
 *   tool.ce asm <in.asm> <out.ce>     -- assembler
 *   tool.ce cc  <in.c>   <out.ce>     -- C compiler (subset)
 *   tool.ce ld  <a.o b.o ..> <out.ce> -- linker (last arg = output)
 */
#include "../ce_abi.h"
#include "obj.h"

/* freestanding libc substitutes (no CRT linked into .ce) */
static int t_strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    if (*a < *b) return -1;
    if (*a > *b) return 1;
    return 0;
}
static void *t_memset(void *p, int c, unsigned n) {
    unsigned char *q = (unsigned char *)p;
    while (n--) *q++ = (unsigned char)c;
    return p;
}
static void *t_memcpy(void *d, const void *s, unsigned n) {
    unsigned char *dd = (unsigned char *)d;
    const unsigned char *ss = (const unsigned char *)s;
    while (n--) *dd++ = *ss++;
    return d;
}
#define strcmp t_strcmp
#define memset t_memset
#define memcpy t_memcpy

extern catos_api_t *__ce_api;
#define api() (__ce_api)

/* ---------------- error reporting ---------------- */
static char errbuf[160];

static void tool_error(const char *fmt, uint32_t a, uint32_t b) {
    char t[16];
    int n = 0;
    /* tiny snprintf replacement: %s handled by caller split, we print
     * numeric args via print_int and string args via write. */
    api()->write("tool: ");
    /* simplest: caller passes fully formatted pieces */
    (void)fmt; (void)a; (void)b; (void)t; (void)n;
    api()->write(errbuf);
    api()->write("\n");
}

/* format an error message into errbuf, then callers call tool_error */
static void err_set(const char *s) {
    int i = 0;
    while (s[i] && i < (int)sizeof(errbuf) - 1) { errbuf[i] = s[i]; i++; }
    errbuf[i] = 0;
}

/* ---------------- memory helpers ---------------- */
static void *xalloc(uint32_t size) {
    void *p = api()->alloc(size);
    if (!p) { err_set("out of memory"); tool_error("", 0, 0); }
    return p;
}

/* ---------------- file IO ---------------- */
/* `binary` must be 1 for CTO1 object files: their code/data legitimately end
 * in zero bytes, and stripping trailing NULs shortens the buffer so ld's
 * bounds check fails with a bogus "bounds fail need=N".  Source files (.c /
 * .asm) are text and want the trailing NULs (left by the editor) removed. */
static uint8_t *read_file(const char *path, uint32_t *size_out, int binary) {
    int sz = api()->fsize(path);
    if (sz < 0) { err_set("cannot open input"); tool_error("", 0, 0); return 0; }
    if ((uint32_t)sz > TOOL_MAX_SRC) { err_set("input too big"); tool_error("", 0, 0); return 0; }
    uint8_t *buf = (uint8_t *)api()->alloc((uint32_t)sz + 1);
    if (!buf) { err_set("out of memory"); tool_error("", 0, 0); return 0; }
    /* NOTE: the kernel's fs_read_text() reads max-1 bytes (it reserves one
     * byte for a NUL terminator), so pass sz+1 to get the full file. */
    if (api()->cat(path, (char *)buf, sz + 1) < 0) {
        err_set("read failed"); tool_error("", 0, 0); api()->free(buf); return 0;
    }
    buf[sz] = 0;
    if (!binary) {
        /* text sources: strip trailing NULs an editor may have left behind */
        while (sz > 0 && buf[sz - 1] == 0) sz--;
    }
    *size_out = (uint32_t)sz;
    return buf;
}

static int write_ce(const char *path, const uint8_t *image, uint32_t image_size,
                    uint32_t bss, uint32_t api_off) {
    /* CE01 + entry + bss + api + image_size (20 bytes) + image */
    uint8_t *out = (uint8_t *)api()->alloc(image_size + 20);
    if (!out) { err_set("out of memory"); tool_error("", 0, 0); return -1; }
    out[0] = 'C'; out[1] = 'E'; out[2] = '0'; out[3] = '1';
    out[4] = 0; out[5] = 0; out[6] = 0; out[7] = 0;          /* entry = 0 */
    out[8]  = (uint8_t)(bss & 0xFF); out[9]  = (uint8_t)((bss >> 8) & 0xFF);
    out[10] = (uint8_t)((bss >> 16) & 0xFF); out[11] = (uint8_t)((bss >> 24) & 0xFF);
    out[12] = (uint8_t)(api_off & 0xFF); out[13] = (uint8_t)((api_off >> 8) & 0xFF);
    out[14] = (uint8_t)((api_off >> 16) & 0xFF); out[15] = (uint8_t)((api_off >> 24) & 0xFF);
    out[16] = (uint8_t)(image_size & 0xFF); out[17] = (uint8_t)((image_size >> 8) & 0xFF);
    out[18] = (uint8_t)((image_size >> 16) & 0xFF); out[19] = (uint8_t)((image_size >> 24) & 0xFF);
    for (uint32_t i = 0; i < image_size; i++) out[20 + i] = image[i];
    int rc = api()->save(path, (const char *)out, image_size + 20);
    api()->free(out);
    return rc;
}

/* ---------------- symbol table helpers ---------------- */
/* find symbol by name; returns index or ~0 */
static uint32_t obj_find_sym(obj_file *o, const char *name) {
    for (uint32_t i = 0; i < o->nsym; i++) {
        const char *n = o->syms[i].name;
        int k = 0;
        while (n[k] && n[k] == name[k]) k++;
        if (n[k] == 0 && name[k] == 0) return i;
    }
    return 0xFFFFFFFFu;
}

static uint32_t obj_add_sym(obj_file *o, const char *name, uint8_t flags, uint32_t value) {
    if (o->nsym >= TOOL_MAX_SYM) { err_set("too many symbols"); tool_error("", 0, 0); return 0xFFFFFFFFu; }
    obj_sym *s = &o->syms[o->nsym];
    int i = 0;
    while (name[i] && i < 15) { s->name[i] = name[i]; i++; }
    s->name[i] = 0;
    s->flags = flags; s->pad = 0; s->pad2 = 0; s->value = value;
    return o->nsym++;
}

static void obj_add_rel(obj_file *o, uint32_t off, uint32_t sym, uint8_t type, uint8_t len) {
    if (o->nrel >= TOOL_MAX_REL) { err_set("too many relocs"); tool_error("", 0, 0); return; }
    obj_rel *r = &o->rels[o->nrel++];
    r->off = off; r->sym = sym; r->type = type; r->len = len; r->pad = 0; r->pad2 = 0;
}
