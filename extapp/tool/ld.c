/* tool/ld.c - in-guest linker: merges CTO1 object files into a .ce.
 *
 *   ld <a.o> [<b.o> ...] <out.ce>
 *
 * Rules:
 *   - code sections are concatenated in argument order; bss sizes add up
 *   - global symbols keep their module offset + module code base; extern
 *     references resolve against any module's global (or the special
 *     "__ce_api" slot, see below); an unresolved extern is an error
 *   - absolute relocs (REL_ABS32) patch a 32-bit address that must be the
 *     runtime address, i.e. value + CE_LOAD_BASE
 *   - relative relocs (REL_REL32) patch target - (here+4)
 *   - if any object references __ce_api, a 4-byte slot is appended to the
 *     image and the .ce header's api offset points at it (the CatOS
 *     loader writes the API-table address into that slot before entry)
 *   - the entry symbol must resolve to offset 0 of the merged image
 */
#include "../ce_abi.h"
#include <string.h>
#include "obj.h"
#include "common.c"

#define CE_LOAD_BASE 0x2000000u

typedef struct ld_sym {
    char     name[16];
    uint32_t value;       /* runtime address for globals / __ce_api slot */
    uint8_t  flags;       /* SYM_GLOBAL when defined */
    uint8_t  is_ce_api;   /* the special slot */
} ld_sym;

typedef struct ld_ctx {
    ld_sym   syms[TOOL_MAX_SYM];
    uint32_t nsym;
    uint32_t code_base;   /* start offset of each module inside merged code */
    uint8_t *out;
    uint32_t out_size;
    uint32_t bss;
    uint32_t entry;
    uint32_t api_off;
    int      failed;
} ld_ctx;

static uint32_t ld_find(ld_ctx *L, const char *name) {
    for (uint32_t i = 0; i < L->nsym; i++) {
        const char *n = L->syms[i].name;
        int k = 0;
        while (n[k] && n[k] == name[k]) k++;
        if (n[k] == 0 && name[k] == 0) return i;
    }
    return 0xFFFFFFFFu;
}

static uint32_t ld_add(ld_ctx *L, const char *name) {
    if (L->nsym >= TOOL_MAX_SYM) { err_set("too many symbols"); tool_error("",0,0); L->failed = 1; return 0xFFFFFFFFu; }
    ld_sym *s = &L->syms[L->nsym];
    int i = 0;
    while (name[i] && i < 15) { s->name[i] = name[i]; i++; }
    s->name[i] = 0;
    s->value = 0; s->flags = 0; s->is_ce_api = 0;
    return L->nsym++;
}

/* parse a CTO1 object from memory */
static int obj_parse(const uint8_t *buf, uint32_t len, obj_file *o) {
    if (len < 28) { api()->write("obj_parse: len too small "); api()->print_int(len); api()->write("\n"); return -1; }
    uint32_t p = 0;
    uint32_t rd(void) {
        uint32_t v = (uint32_t)buf[p] | ((uint32_t)buf[p+1] << 8) |
                     ((uint32_t)buf[p+2] << 16) | ((uint32_t)buf[p+3] << 24);
        p += 4; return v;
    }
    if (rd() != OBJ_MAGIC) { api()->write("obj_parse: magic fail\n"); return -1; }
    o->code_size = rd(); o->bss_size = rd(); o->entry = rd(); o->api_off = rd();
    o->nsym = rd(); o->nrel = rd();
    if (p + o->nsym * 24 + o->nrel * 12 + o->code_size > len) {
        api()->write("obj_parse: bounds fail need="); api()->print_int(p + o->nsym * 24 + o->nrel * 12 + o->code_size);
        api()->write("\n");
        return -1;
    }
    o->syms = (obj_sym *)api()->alloc(sizeof(obj_sym) * (o->nsym ? o->nsym : 1));
    o->rels = (obj_rel *)api()->alloc(sizeof(obj_rel) * (o->nrel ? o->nrel : 1));
    o->code = (uint8_t *)api()->alloc(o->code_size ? o->code_size : 1);
    if (!o->syms || !o->rels || !o->code) { err_set("out of memory"); tool_error("",0,0); return -1; }
    for (uint32_t i = 0; i < o->nsym; i++) {
        obj_sym *s = &o->syms[i];
        for (int k = 0; k < 16; k++) s->name[k] = (char)buf[p++];
        s->flags = buf[p++]; s->pad = buf[p++]; s->pad2 = (uint16_t)((uint16_t)buf[p] | ((uint16_t)buf[p+1] << 8)); p += 2;
        s->value = rd();
    }
    for (uint32_t i = 0; i < o->nrel; i++) {
        obj_rel *r = &o->rels[i];
        r->off = rd(); r->sym = rd();
        r->type = buf[p++];
        r->len = buf[p++];
        r->pad = buf[p++]; r->pad2 = (uint16_t)buf[p++];
    }
    for (uint32_t i = 0; i < o->code_size; i++) o->code[i] = buf[p++];
    return 0;
}

static void patch32(ld_ctx *L, uint32_t off, uint32_t v) {
    L->out[off] = (uint8_t)(v & 0xFF);
    L->out[off+1] = (uint8_t)((v >> 8) & 0xFF);
    L->out[off+2] = (uint8_t)((v >> 16) & 0xFF);
    L->out[off+3] = (uint8_t)((v >> 24) & 0xFF);
}

/* merge obj_file[] into a .ce; shared by asm (single obj in memory)
 * and ld (objects parsed from disk). */
int link_objs(obj_file *objs, uint32_t nobj, const char *out_path) {
    /* ld_ctx is ~9 KB; the CE stack is 8 KiB, so keep it on the heap */
    ld_ctx *L = (ld_ctx *)api()->alloc(sizeof(ld_ctx));
    if (!L) { err_set("out of memory"); tool_error("",0,0); return -1; }
    memset(L, 0, sizeof(ld_ctx));
    L->entry = 0xFFFFFFFFu;
    L->api_off = 0xFFFFFFFFu;
    L->out = (uint8_t *)api()->alloc(TOOL_MAX_CODE + 64);
    if (!L->out) { err_set("out of memory"); tool_error("",0,0); api()->free(L); return -1; }

    for (uint32_t m = 0; m < nobj; m++) {
        obj_file *o = &objs[m];
        uint32_t mod_base = L->out_size;      /* merged start of this module */
        /* import symbols */
        for (uint32_t i = 0; i < o->nsym; i++) {
            obj_sym *s = &o->syms[i];
            if (s->flags & SYM_EXTERN) continue;
            uint32_t idx = ld_find(L, s->name);
            if (idx == 0xFFFFFFFFu) {
                idx = ld_add(L, s->name);
                if (L->failed) { api()->free(L->out); api()->free(L); return -1; }
            } else if (L->syms[idx].flags & SYM_GLOBAL) {
                api()->write("ld: duplicate symbol ");
                api()->write(s->name);
                api()->write("\n");
                api()->free(L->out); api()->free(L); return -1;
            }
            L->syms[idx].value = mod_base + s->value + CE_LOAD_BASE;
            L->syms[idx].flags = SYM_GLOBAL;
        }
        /* copy code */
        if (L->out_size + o->code_size > TOOL_MAX_CODE) {
            err_set("linked image too big"); tool_error("",0,0);
            api()->free(L->out); api()->free(L); return -1;
        }
        memcpy(L->out + L->out_size, o->code, o->code_size);
        L->out_size += o->code_size;
        L->bss += o->bss_size;
        if (o->entry != 0xFFFFFFFFu && L->entry == 0xFFFFFFFFu) L->entry = mod_base + o->entry;
    }
    /* fix relocs: pass 2, after all module symbols are merged */
    uint32_t pass2_base = 0;
    for (uint32_t m = 0; m < nobj; m++) {
        obj_file *o = &objs[m];
        uint32_t mod_base = pass2_base;
        for (uint32_t i = 0; i < o->nrel; i++) {
            obj_rel *r = &o->rels[i];
            obj_sym *ts = &o->syms[r->sym];
            uint32_t moff = mod_base + r->off;   /* merged offset */
            uint32_t target;
            if (ts->flags & SYM_EXTERN) {
                /* resolve against merged symbols or __ce_api */
                uint32_t fi = ld_find(L, ts->name);
                if (fi == 0xFFFFFFFFu) {
                    if (strcmp(ts->name, "__ce_api") == 0) {
                        /* slot not allocated yet; allocate at end of image */
                        if (L->api_off == 0xFFFFFFFFu) {
                            L->api_off = L->out_size;
                            L->out_size += 4;
                        }
                        target = CE_LOAD_BASE + L->api_off;
                    } else {
                        api()->write("ld: undefined symbol ");
                        api()->write(ts->name);
                        api()->write("\n");
                        api()->free(L->out); api()->free(L); return -1;
                    }
                } else {
                    target = L->syms[fi].value;
                }
            } else {
                target = CE_LOAD_BASE + mod_base + ts->value;
            }
            if (r->type == REL_ABS32) patch32(L, moff, target);
            else {
                /* REL_REL32: r->off points at the opcode, len is the whole
                 * instruction length; the immediate sits at off+len-4 and
                 * the displacement is target - (base + off + len). */
                uint32_t ln = (r->len ? r->len : 4);
                patch32(L, moff + ln - 4, target - (CE_LOAD_BASE + moff + ln));
            }
        }
        pass2_base += o->code_size;
    }
    /* check entry at offset 0 */
    if (L->entry != 0) {
        err_set("entry not at offset 0"); tool_error("",0,0);
        api()->free(L->out); api()->free(L); return -1;
    }
    int rc = write_ce(out_path, L->out, L->out_size, L->bss,
                      (L->api_off == 0xFFFFFFFFu) ? 0 : L->api_off);
    uint32_t out_sz = L->out_size, out_bss = L->bss;
    api()->free(L->out); api()->free(L);
    if (rc < 0) { err_set("cannot write .ce"); tool_error("",0,0); return -1; }
    api()->write("ld: wrote ");
    api()->write(out_path);
    api()->write(" (");
    api()->print_int((int)out_sz);
    api()->write(" bytes, bss ");
    api()->print_int((int)out_bss);
    api()->write(")\n");
    return 0;
}

/* link argv[1 .. argc-2] into argv[argc-1] */
int tool_ld(int argc, char **argv) {
    if (argc < 3) { err_set("usage: ld <a.o ...> <out.ce>"); tool_error("",0,0); return -1; }
    int n_in = argc - 2;
    const char *out_path = argv[argc - 1];
    obj_file *objs = (obj_file *)api()->alloc(sizeof(obj_file) * (uint32_t)n_in);
    if (!objs) { err_set("out of memory"); tool_error("",0,0); return -1; }
    for (int m = 0; m < n_in; m++) {
        uint32_t sz;
        uint8_t *buf = read_file(argv[1 + m], &sz, 1);
        if (!buf) { api()->free(objs); return -1; }
        if (obj_parse(buf, sz, &objs[m]) != 0) {
            err_set("bad object file"); tool_error("",0,0);
            api()->free(buf); api()->free(objs); return -1;
        }
        api()->free(buf);
    }
    int rc = link_objs(objs, (uint32_t)n_in, out_path);
    for (int m = 0; m < n_in; m++) {
        api()->free(objs[m].code); api()->free(objs[m].syms); api()->free(objs[m].rels);
    }
    api()->free(objs);
    return rc;
}
