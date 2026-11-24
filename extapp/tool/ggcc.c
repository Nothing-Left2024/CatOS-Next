/* tool/gcc.c - in-guest C-subset compiler ("small gcc").
 * (file kept as ggcc.c for history; command is invoked as `gcc`)
 *
 *   gcc <in.c> <out.s>
 *
 * Subset:
 *   - int-typed functions, globals and locals
 *   - statements: { } ; expr; return e; if (e) s [else s]; while (e) s;
 *     for (init;cond;step) s; do s while (e); break; continue
 *   - expressions: standard precedence, || && == != < <= > >= + - * / %,
 *     unary - !, ++/-- (prefix and postfix), compound assignment
 *     (+= -= *= /= %=), parentheses, calls, int literals, variables,
 *     string literals (as write("...") argument)
 *   - builtins: write("..."), printf("...") [alias of write], print_int(e),
 *     print_hex(e)
 *   - preprocessor lines (#include, #define, ...) are ignored, so the usual
 *     `#include <stdio.h>` header compiles (headers are not needed: the
 *     output functions above are built in)
 *
 * Rules:
 *   - the first function MUST be main (case-insensitive: Main/MAIN accepted;
 *     CE loader jumps to offset 0)
 *   - args at [ebp+8+4k], locals at [ebp-4-4k]
 *   - string constants and initialized globals are emitted AFTER the code
 *     (data lives at the tail of the .o "code" blob)
 */
#include "../ce_abi.h"
#include "obj.h"
#include "common.c"

#define MAX_TOK  4096
#define MAX_SYM  192
#define STR_POOL 512
#define MAX_GINIT 32
#define MAX_STRS 32

enum { KW_RETURN, KW_IF, KW_ELSE, KW_WHILE, KW_INT,
       KW_FOR, KW_DO, KW_BREAK, KW_CONTINUE, KW_NONE };
#define LOOP_STACK 16

typedef struct tok {
    uint8_t kind;    /* 0 num, 1 id, 2 str, 3 op, 4 eof */
    uint8_t kw;      /* keyword id when kind==1 */
    int32_t ival;    /* numeric value / string length */
    uint32_t a;      /* id: start in src; str: index into str_pool */
} tok;

typedef struct csym {
    char     name[24];
    uint8_t  kind;   /* 1 local, 2 global */
    int32_t  off;    /* ebp offset (local) */
    uint32_t gid;    /* global ordinal */
} csym;

typedef struct cc_ctx {
    const char *src;
    uint32_t len;
    tok toks[MAX_TOK];
    uint32_t ntoks, ti;
    char str_pool[STR_POOL];
    uint32_t str_pool_len;
    struct { uint32_t start, len; } strs[MAX_STRS];
    uint32_t nstrs;
    struct { uint32_t gid; int32_t val; } ginit[MAX_GINIT];
    uint32_t nginit;
    csym syms[MAX_SYM];
    uint32_t nsym, nglobals, nlocals;
    uint32_t label_seq;
    /* loop context stack for break / continue: (continue, break) label pairs */
    struct { uint32_t cont, brk; } loops[LOOP_STACK];
    int nloops;
    int  failed;
    char *out;
    uint32_t out_len, out_cap;
} cc_ctx;

static const char *kw_names[] = { "return", "if", "else", "while", "int",
                                  "for", "do", "break", "continue", 0 };

static void cc_err(cc_ctx *c, const char *msg) { err_set(msg); tool_error("", 0, 0); c->failed = 1; }
static int is_idc(char ch) {
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
           (ch >= '0' && ch <= '9') || ch == '_';
}

/* ---------- output ---------- */
static void oput(cc_ctx *c, const char *s) {
    uint32_t n = 0;
    while (s[n]) n++;
    uint32_t need = c->out_len + n + 1;
    if (need > c->out_cap) {
        uint32_t nc = c->out_cap ? c->out_cap * 2u : 8192u;
        if (nc < need) nc = need;              /* never shrink below demand */
        nc = (nc + 7u) & ~7u;
        char *nb = (char *)api()->alloc(nc);
        if (!nb) { cc_err(c, "out of memory"); return; }
        for (uint32_t i = 0; i < c->out_len; i++) nb[i] = c->out[i];
        if (c->out) api()->free(c->out);
        c->out = nb; c->out_cap = nc;
    }
    for (uint32_t i = 0; i < n; i++) c->out[c->out_len++] = s[i];
    c->out[c->out_len] = 0;
}
static void oputn(cc_ctx *c, int32_t v) {
    char b[16]; int i = 0;
    uint32_t u = (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
    if (v < 0) b[i++] = '-';
    if (u == 0) b[i++] = '0';
    while (u) { b[i++] = (char)('0' + u % 10); u /= 10; }
    for (int k = i - 1; k >= 0; k--) oput(c, (const char[]){ b[k], 0 });
}
static void emit_lbl(cc_ctx *c, uint32_t l) { oput(c, "L"); oputn(c, (int32_t)l); oput(c, ":\n"); }
static void emit_jmp(cc_ctx *c, const char *op, uint32_t l) {
    oput(c, op); oput(c, " L"); oputn(c, (int32_t)l); oput(c, "\n");
}
static uint32_t new_label(cc_ctx *c) { return c->label_seq++; }

/* ---------- lexer ---------- */
static void cc_lex(cc_ctx *c) {
    uint32_t p = 0;
    c->ntoks = 0;
    /* skip UTF-8 BOM (EF BB BF) if present */
    if (c->len >= 3 && (uint8_t)c->src[0] == 0xEF && (uint8_t)c->src[1] == 0xBB && (uint8_t)c->src[2] == 0xBF) p = 3;
    while (p < c->len && c->ntoks < MAX_TOK - 1) {
        int bol = 1;   /* are we still at the beginning of a line? */
        while (p < c->len) {
            char ch = c->src[p];
            if (ch == '\n') { p++; bol = 1; continue; }
            if (ch == ' ' || ch == '\t' || ch == '\r') { p++; continue; }
            /* Preprocessor directives (#include, #define, ...) are ignored.
             * This compiler has no preprocessor and no headers -- write(),
             * print_int() and print_hex() are built in -- but real-world
             * C starts with `#include <stdio.h>`, so skipping the directive
             * line lets that familiar form compile instead of dying with a
             * cryptic "top-level syntax error" on the '#'. */
            if (bol && ch == '#') {
                while (p < c->len && c->src[p] != '\n') p++;
                continue;
            }
            if (ch == '/' && p + 1 < c->len && c->src[p + 1] == '/') {
                while (p < c->len && c->src[p] != '\n') p++;
                continue;
            }
            bol = 0;
            break;
        }
        if (p >= c->len) break;
        char ch = c->src[p];
        tok *t = &c->toks[c->ntoks];
        if (ch >= '0' && ch <= '9') {
            int32_t v = 0;
            while (p < c->len && c->src[p] >= '0' && c->src[p] <= '9') v = v * 10 + (c->src[p++] - '0');
            t->kind = 0; t->ival = v; c->ntoks++; continue;
        }
        if (is_idc(ch)) {
            uint32_t s = p;
            while (p < c->len && is_idc(c->src[p])) p++;
            t->kind = 1; t->a = s; t->kw = KW_NONE;
            uint32_t n = p - s;
            for (int k = 0; kw_names[k]; k++) {
                const char *kw = kw_names[k];
                uint32_t m = 0;
                while (kw[m] && m < n && kw[m] == c->src[s + m]) m++;
                if (kw[m] == 0 && m == n) { t->kw = (uint8_t)k; break; }
            }
            c->ntoks++; continue;
        }
        if (ch == '"') {
            p++;
            uint32_t start = c->str_pool_len;
            while (p < c->len && c->src[p] != '"') {
                char pc = c->src[p];
                if (pc == '\\' && p + 1 < c->len) {
                    char nx = c->src[p + 1];
                    if (nx == 'n') { if (c->str_pool_len < STR_POOL - 1) c->str_pool[c->str_pool_len++] = '\n'; p += 2; continue; }
                    if (nx == 't') { if (c->str_pool_len < STR_POOL - 1) c->str_pool[c->str_pool_len++] = '\t'; p += 2; continue; }
                    if (nx == '\\') { if (c->str_pool_len < STR_POOL - 1) c->str_pool[c->str_pool_len++] = '\\'; p += 2; continue; }
                    if (nx == '"') { if (c->str_pool_len < STR_POOL - 1) c->str_pool[c->str_pool_len++] = '"'; p += 2; continue; }
                }
                if (c->str_pool_len < STR_POOL - 1) c->str_pool[c->str_pool_len++] = pc;
                p++;
            }
            if (p < c->len) p++;
            if (c->str_pool_len < STR_POOL - 1) c->str_pool[c->str_pool_len++] = 0;
            t->kind = 2; t->a = start;
            t->ival = (int32_t)(c->str_pool_len - start);
            c->ntoks++; continue;
        }
        static const char *ops[] = { "<=", ">=", "==", "!=", "&&", "||",
                                     "++", "--", "+=", "-=", "*=", "/=", "%=", 0 };
        int matched = 0;
        for (int k = 0; ops[k]; k++) {
            const char *op = ops[k];
            if (p + 1 < c->len && c->src[p] == op[0] && c->src[p + 1] == op[1]) {
                t->kind = 3; t->a = p; p += 2; matched = 1; break;
            }
        }
        if (!matched) { t->kind = 3; t->a = p; p++; }
        c->ntoks++;
    }
    tok *e = &c->toks[c->ntoks];
    e->kind = 4; e->ival = 0; e->a = 0; e->kw = 0;
    c->ntoks++;
}

static int tk_op(cc_ctx *c, const char *op) {
    const tok *t = &c->toks[c->ti];
    if (t->kind != 3) return 0;
    const char *s = c->src + t->a;
    int k = 0;
    while (op[k] && s[k] == op[k]) k++;
    return op[k] == 0;
}
static void tk_next(cc_ctx *c) { if (c->ti < c->ntoks) c->ti++; }

static int tk_kw(cc_ctx *c, uint8_t kw) {
    const tok *t = &c->toks[c->ti];
    return t->kind == 1 && t->kw == kw;
}
static int tk_id(cc_ctx *c) {
    const tok *t = &c->toks[c->ti];
    return t->kind == 1 && t->kw == KW_NONE;
}
/* compare a source identifier at [a, a+n) against a literal */
static int id_eq(cc_ctx *c, uint32_t a, uint32_t n, const char *lit) {
    uint32_t k = 0;
    while (lit[k] && k < n && c->src[a + k] == lit[k]) k++;
    return lit[k] == 0 && k == n;
}

/* Case-insensitive variant, used only for the entry-point name so that the
 * common `Main()` spelling does not trip up newcomers. */
static int id_eq_ci(cc_ctx *c, uint32_t a, uint32_t n, const char *lit) {
    uint32_t k = 0;
    while (lit[k] && k < n) {
        char x = c->src[a + k], y = lit[k];
        if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
        if (!(x == y)) return 0;
        k++;
    }
    return lit[k] == 0 && k == n;
}

/* ---------- symbols ---------- */
static uint32_t cc_find(cc_ctx *c, const char *name, uint32_t n) {
    for (uint32_t i = 0; i < c->nsym; i++) {
        const char *s = c->syms[i].name;
        uint32_t k = 0;
        while (s[k] && k < n && s[k] == name[k]) k++;
        if (s[k] == 0 && k == n) return i;
    }
    return 0xFFFFFFFFu;
}
static uint32_t cc_add(cc_ctx *c, const char *name, uint32_t n, uint8_t kind, int32_t off) {
    if (c->nsym >= MAX_SYM) { cc_err(c, "too many symbols"); return 0xFFFFFFFFu; }
    csym *s = &c->syms[c->nsym];
    uint32_t k = 0;
    while (k < n && k < 23) { s->name[k] = name[k]; k++; }
    s->name[k] = 0;
    s->kind = kind; s->off = off;
    s->gid = (kind == 2) ? c->nglobals++ : 0;
    return c->nsym++;
}

/* ---------- expression codegen (result in eax) ---------- */
static void gen_expr(cc_ctx *c);
static void gen_mul2(cc_ctx *c);
static void gen_add2(cc_ctx *c);
static void gen_cmp2(cc_ctx *c);
static void gen_land(cc_ctx *c);
static void gen_lor(cc_ctx *c);

static void gen_str(cc_ctx *c, uint32_t pool_start) {
    /* allocate S<n> for this string constant */
    if (c->nstrs >= MAX_STRS) { cc_err(c, "too many strings"); return; }
    c->strs[c->nstrs].start = pool_start;
    c->strs[c->nstrs].len = 0;   /* filled by caller? we set len via pool scan */
    uint32_t n = c->nstrs;
    c->nstrs++;
    oput(c, "mov eax, S"); oputn(c, (int32_t)n); oput(c, "\n");
}

static void gen_id_load(cc_ctx *c, uint32_t si) {
    csym *s = &c->syms[si];
    if (s->kind == 1) {
        oput(c, "mov eax, [ebp");
        if (s->off < 0) { oput(c, "-"); oputn(c, (int32_t)(-s->off)); }
        else { oput(c, "+"); oputn(c, s->off); }
        oput(c, "]\n");
    } else {
        oput(c, "mov eax, [G"); oputn(c, (int32_t)s->gid); oput(c, "]\n");
    }
}
static void gen_id_store(cc_ctx *c, uint32_t si) {
    csym *s = &c->syms[si];
    if (s->kind == 1) {
        oput(c, "mov [ebp");
        if (s->off < 0) { oput(c, "-"); oputn(c, (int32_t)(-s->off)); }
        else { oput(c, "+"); oputn(c, s->off); }
        oput(c, "], eax\n");
    } else {
        oput(c, "mov [G"); oputn(c, (int32_t)s->gid); oput(c, "], eax\n");
    }
}

static void gen_primary(cc_ctx *c) {
    const tok *t = &c->toks[c->ti];
    if (t->kind == 0) {
        oput(c, "mov eax, "); oputn(c, t->ival); oput(c, "\n");
        tk_next(c); return;
    }
    if (t->kind == 2) {
        gen_str(c, t->a);
        tk_next(c); return;
    }
    if (t->kind == 1 && t->kw == KW_NONE) {
        uint32_t nlen = 0;
        while (nlen < 23 && c->src[t->a + nlen] && is_idc(c->src[t->a + nlen])) nlen++;
        int is_call = (c->ti + 1 < c->ntoks && c->toks[c->ti + 1].kind == 3 &&
                       c->src[c->toks[c->ti + 1].a] == '(');
        if (is_call) {
            int builtin = -1;
            /* printf("...") is the familiar spelling of write("...") in
             * this subset: only a single string literal is supported, which
             * covers the ubiquitous Hello-World pattern. */
            if (id_eq(c, t->a, nlen, "write") || id_eq(c, t->a, nlen, "printf")) builtin = 0;
            else if (id_eq(c, t->a, nlen, "print_int")) builtin = 1;
            else if (id_eq(c, t->a, nlen, "print_hex")) builtin = 2;
            if (builtin >= 0) {
                tk_next(c); tk_next(c);   /* name ( */
                if (builtin == 0) {
                    const tok *a = &c->toks[c->ti];
                    if (a->kind != 2) { cc_err(c, "write() needs a string"); return; }
                    gen_str(c, a->a);
                    tk_next(c);
                    if (tk_op(c, ")")) tk_next(c);
                } else {
                    gen_expr(c);
                    if (c->failed) return;
                    if (tk_op(c, ")")) tk_next(c);
                }
                oput(c, "push eax\n");
                oput(c, "mov eax, [__ce_api]\n");
                if (builtin == 0) oput(c, "call [eax]\n");
                else if (builtin == 1) oput(c, "call [eax+56]\n");
                else oput(c, "call [eax+60]\n");
                oput(c, "add esp, 4\n");
                oput(c, "mov eax, 0\n");
                return;
            }
            char fname[24];
            uint32_t k;
            for (k = 0; k < nlen && k < 23; k++) fname[k] = c->src[t->a + k];
            fname[k] = 0;
            tk_next(c); tk_next(c);
            uint32_t nargs = 0;
            if (!tk_op(c, ")")) {
                for (;;) {
                    gen_expr(c);
                    if (c->failed) return;
                    oput(c, "push eax\n");
                    nargs++;
                    if (tk_op(c, ",")) { tk_next(c); continue; }
                    break;
                }
            }
            if (tk_op(c, ")")) tk_next(c);
            oput(c, "call "); oput(c, fname); oput(c, "\n");
            oput(c, "add esp, "); oputn(c, (int32_t)(nargs * 4)); oput(c, "\n");
            return;
        }
        uint32_t si = cc_find(c, c->src + t->a, nlen);
        if (si == 0xFFFFFFFFu) { cc_err(c, "undeclared variable"); return; }
        gen_id_load(c, si);
        tk_next(c);
        /* postfix ++ / -- : result is the OLD value (already in eax), and
         * the variable is updated with eax +/- 1 via edx as scratch. */
        if (c->ti < c->ntoks && c->toks[c->ti].kind == 3) {
            const char *op2 = c->src + c->toks[c->ti].a;
            if (op2[0] == '+' && op2[1] == '+') {
                tk_next(c);
                oput(c, "mov edx, eax\ninc eax\n");
                gen_id_store(c, si);
                oput(c, "mov eax, edx\n");
                return;
            }
            if (op2[0] == '-' && op2[1] == '-') {
                tk_next(c);
                oput(c, "mov edx, eax\ndec eax\n");
                gen_id_store(c, si);
                oput(c, "mov eax, edx\n");
                return;
            }
        }
        return;
    }
    cc_err(c, "bad expression");
}

static void gen_mul2(cc_ctx *c) {
    gen_primary(c);
    for (;;) {
        if (tk_op(c, "*")) {
            tk_next(c);
            oput(c, "push eax\n");
            gen_primary(c);
            oput(c, "mov ecx, eax\npop eax\nimul ecx\n");
            continue;
        }
        if (tk_op(c, "/")) {
            tk_next(c);
            oput(c, "push eax\n");
            gen_primary(c);
            oput(c, "mov ecx, eax\npop eax\ncdq\nidiv ecx\n");
            continue;
        }
        if (tk_op(c, "%")) {
            tk_next(c);
            oput(c, "push eax\n");
            gen_primary(c);
            oput(c, "mov ecx, eax\npop eax\ncdq\nidiv ecx\nmov eax, edx\n");
            continue;
        }
        break;
    }
}

static void gen_add2(cc_ctx *c) {
    gen_mul2(c);
    for (;;) {
        if (tk_op(c, "+")) {
            tk_next(c);
            oput(c, "push eax\n");
            gen_mul2(c);
            oput(c, "mov ecx, eax\npop eax\nadd eax, ecx\n");
            continue;
        }
        if (tk_op(c, "-") && !tk_op(c, "--")) {
            tk_next(c);
            oput(c, "push eax\n");
            gen_mul2(c);
            oput(c, "mov ecx, eax\npop eax\nsub eax, ecx\n");
            continue;
        }
        break;
    }
}

static void gen_cmp2(cc_ctx *c) {
    gen_add2(c);
    for (;;) {
        const char *setcc = 0;
        if (tk_op(c, "<=")) setcc = "setle";
        else if (tk_op(c, ">=")) setcc = "setge";
        else if (tk_op(c, "==")) setcc = "sete";
        else if (tk_op(c, "!=")) setcc = "setne";
        else if (tk_op(c, "<")) setcc = "setl";
        else if (tk_op(c, ">")) setcc = "setg";
        if (setcc) {
            tk_next(c);
            oput(c, "push eax\n");
            gen_add2(c);
            oput(c, "mov ecx, eax\npop eax\n");
            oput(c, "cmp eax, ecx\nmov eax, 0\n");
            oput(c, setcc); oput(c, " al\n");
            continue;
        }
        break;
    }
}

static void gen_land(cc_ctx *c) {
    gen_cmp2(c);
    while (tk_op(c, "&&")) {
        tk_next(c);
        oput(c, "cmp eax, 0\n");
        uint32_t lf = new_label(c), le = new_label(c);
        emit_jmp(c, "je", lf);
        gen_cmp2(c);
        oput(c, "cmp eax, 0\n");
        emit_jmp(c, "je", lf);
        oput(c, "mov eax, 1\n");
        emit_jmp(c, "jmp", le);
        emit_lbl(c, lf);
        oput(c, "mov eax, 0\n");
        emit_lbl(c, le);
    }
}

static void gen_lor(cc_ctx *c) {
    gen_land(c);
    while (tk_op(c, "||")) {
        tk_next(c);
        oput(c, "cmp eax, 0\n");
        uint32_t lt = new_label(c), le = new_label(c);
        emit_jmp(c, "jne", lt);
        gen_land(c);
        oput(c, "cmp eax, 0\n");
        emit_jmp(c, "jne", lt);
        oput(c, "mov eax, 0\n");
        emit_jmp(c, "jmp", le);
        emit_lbl(c, lt);
        oput(c, "mov eax, 1\n");
        emit_lbl(c, le);
    }
}

static void gen_expr(cc_ctx *c) {
    /* assignment: id '=' expr, or compound id += -= *= /= %= expr */
    if (c->ti < c->ntoks && c->toks[c->ti].kind == 1 && c->toks[c->ti].kw == KW_NONE) {
        const tok *t = &c->toks[c->ti];
        if (c->ti + 1 < c->ntoks && c->toks[c->ti + 1].kind == 3) {
            const char *s = c->src + c->toks[c->ti + 1].a;
            int compound = 0;
            const char *alu = 0;
            if (s[0] == '=' && s[1] != '=') compound = 1;
            else if (s[0] == '+' && s[1] == '=') { compound = 1; alu = "add"; }
            else if (s[0] == '-' && s[1] == '=') { compound = 1; alu = "sub"; }
            else if (s[0] == '*' && s[1] == '=') { compound = 1; alu = "imul"; }
            else if (s[0] == '/' && s[1] == '=') { compound = 1; alu = "divmod"; }
            else if (s[0] == '%' && s[1] == '=') { compound = 1; alu = "mod"; }
            if (compound) {
                uint32_t nlen = 0;
                while (nlen < 23 && c->src[t->a + nlen] && is_idc(c->src[t->a + nlen])) nlen++;
                uint32_t si = cc_find(c, c->src + t->a, nlen);
                if (si == 0xFFFFFFFFu) { cc_err(c, "undeclared variable"); return; }
                tk_next(c); tk_next(c);            /* id, operator */
                if (alu) {
                    gen_id_load(c, si);            /* eax = old */
                    oput(c, "push eax\n");
                    gen_expr(c);                   /* eax = rhs */
                    if (c->failed) return;
                    oput(c, "mov edx, eax\npop eax\n"); /* eax=old, edx=rhs */
                    if (t_strcmp(alu, "imul") == 0) {
                        oput(c, "imul eax, edx\n");
                    } else if (t_strcmp(alu, "divmod") == 0 || t_strcmp(alu, "mod") == 0) {
                        /* eax=old, edx=rhs here.  idiv needs edx:eax = old,
                         * divisor in a register that cdq won't clobber. */
                        oput(c, "mov ecx, edx\ncdq\nidiv ecx\n");
                        /* quotient in eax, remainder in edx */
                        if (t_strcmp(alu, "mod") == 0) oput(c, "mov eax, edx\n");
                    } else {
                        oput(c, alu); oput(c, " eax, edx\n");
                    }
                } else {
                    gen_expr(c);                   /* plain '=' : eax = rhs */
                    if (c->failed) return;
                }
                gen_id_store(c, si);
                return;
            }
        }
    }
    if (c->ti < c->ntoks && c->toks[c->ti].kind == 3) {
        const char *s = c->src + c->toks[c->ti].a;
        /* prefix ++id / --id : update first, result is the NEW value */
        if ((s[0] == '+' && s[1] == '+') || (s[0] == '-' && s[1] == '-')) {
            int inc = (s[0] == '+');
            if (c->ti + 1 < c->ntoks && c->toks[c->ti + 1].kind == 1 &&
                c->toks[c->ti + 1].kw == KW_NONE) {
                const tok *v = &c->toks[c->ti + 1];
                uint32_t nlen = 0;
                while (nlen < 23 && c->src[v->a + nlen] && is_idc(c->src[v->a + nlen])) nlen++;
                uint32_t si = cc_find(c, c->src + v->a, nlen);
                if (si == 0xFFFFFFFFu) { cc_err(c, "undeclared variable"); return; }
                tk_next(c); tk_next(c);
                gen_id_load(c, si);
                oput(c, inc ? "inc eax\n" : "dec eax\n");
                gen_id_store(c, si);
                return;
            }
        }
        if (s[0] == '-' && s[1] != '-') {
            tk_next(c);
            gen_lor(c);
            oput(c, "neg eax\n");
            return;
        }
        if (s[0] == '!') {
            tk_next(c);
            gen_lor(c);
            oput(c, "cmp eax, 0\nmov eax, 0\nsete al\n");
            return;
        }
        if (s[0] == '(') {
            tk_next(c);
            gen_expr(c);
            if (tk_op(c, ")")) tk_next(c);
            return;
        }
    }
    gen_lor(c);
}

/* ---------- statements ---------- */
static void gen_stmt(cc_ctx *c);

static void gen_block(cc_ctx *c) {
    if (tk_op(c, "{")) tk_next(c);
    while (!c->failed && c->ti < c->ntoks && !tk_op(c, "}")) gen_stmt(c);
    if (tk_op(c, "}")) tk_next(c);
}

static void gen_if(cc_ctx *c) {
    tk_next(c);
    if (tk_op(c, "(")) tk_next(c);
    gen_expr(c);
    if (tk_op(c, ")")) tk_next(c);
    oput(c, "cmp eax, 0\n");
    uint32_t lf = new_label(c), le = new_label(c);
    emit_jmp(c, "je", lf);
    gen_stmt(c);
    if (tk_kw(c, KW_ELSE)) {
        tk_next(c);
        emit_jmp(c, "jmp", le);
        emit_lbl(c, lf);
        gen_stmt(c);
        emit_lbl(c, le);
    } else {
        emit_lbl(c, lf);
    }
}

static void gen_while(cc_ctx *c) {
    tk_next(c);
    uint32_t lt = new_label(c), le = new_label(c);
    emit_lbl(c, lt);
    if (c->nloops < LOOP_STACK) {
        c->loops[c->nloops].cont = lt;
        c->loops[c->nloops].brk = le;
        c->nloops++;
    }
    if (tk_op(c, "(")) tk_next(c);
    gen_expr(c);
    if (tk_op(c, ")")) tk_next(c);
    oput(c, "cmp eax, 0\n");
    emit_jmp(c, "je", le);
    gen_stmt(c);
    emit_jmp(c, "jmp", lt);
    emit_lbl(c, le);
    if (c->nloops > 0) c->nloops--;
}

/* for (init; cond; step) body -- a while with an init before and a step
 * after each iteration.  Any of the three clauses may be empty. */
static void gen_for(cc_ctx *c) {
    tk_next(c);                       /* for */
    if (tk_op(c, "(")) tk_next(c);
    /* init */
    if (!tk_op(c, ";")) { gen_expr(c); if (c->failed) return; }
    if (tk_op(c, ";")) tk_next(c);
    uint32_t lt = new_label(c), ls = new_label(c), lb = new_label(c), le = new_label(c);
    emit_lbl(c, lt);
    /* cond */
    if (!tk_op(c, ";")) {
        gen_expr(c); if (c->failed) return;
        oput(c, "cmp eax, 0\n");
        emit_jmp(c, "je", le);
    }
    if (tk_op(c, ";")) tk_next(c);
    /* Single-pass constraint: the step expression appears in the token
     * stream BEFORE the body, so it must also be emitted before the body.
     * Jump over it to run the body first; `continue` jumps back to ls. */
    emit_jmp(c, "jmp", lb);
    emit_lbl(c, ls);                  /* continue target = start of step */
    if (!tk_op(c, ")")) { gen_expr(c); if (c->failed) return; }
    if (tk_op(c, ")")) tk_next(c);
    emit_jmp(c, "jmp", lt);
    if (c->nloops < LOOP_STACK) {
        c->loops[c->nloops].cont = ls;
        c->loops[c->nloops].brk = le;
        c->nloops++;
    }
    emit_lbl(c, lb);                  /* body */
    gen_stmt(c);
    emit_jmp(c, "jmp", ls);
    emit_lbl(c, le);
    if (c->nloops > 0) c->nloops--;
}

/* do body while (cond); -- always runs the body once. */
static void gen_do(cc_ctx *c) {
    tk_next(c);                       /* do */
    uint32_t lt = new_label(c), lc = new_label(c), le = new_label(c);
    emit_lbl(c, lt);
    if (c->nloops < LOOP_STACK) {
        c->loops[c->nloops].cont = lc;
        c->loops[c->nloops].brk = le;
        c->nloops++;
    }
    gen_stmt(c);                      /* body */
    emit_lbl(c, lc);                  /* continue jumps to condition test */
    if (tk_kw(c, KW_WHILE)) {
        tk_next(c);
        if (tk_op(c, "(")) tk_next(c);
        gen_expr(c); if (c->failed) return;
        if (tk_op(c, ")")) tk_next(c);
        oput(c, "cmp eax, 0\n");
        emit_jmp(c, "jne", lt);
    }
    emit_lbl(c, le);
    if (c->nloops > 0) c->nloops--;
    if (tk_op(c, ";")) tk_next(c);    /* the ';' terminating `do ... while(...);` */
}

static void gen_stmt(cc_ctx *c) {
    if (c->failed) return;
    if (tk_op(c, "{")) { gen_block(c); return; }
    if (tk_kw(c, KW_IF)) { gen_if(c); return; }
    if (tk_kw(c, KW_WHILE)) { gen_while(c); return; }
    if (tk_kw(c, KW_FOR)) { gen_for(c); return; }
    if (tk_kw(c, KW_DO)) { gen_do(c); return; }
    if (tk_kw(c, KW_BREAK)) {
        tk_next(c);
        if (tk_op(c, ";")) tk_next(c);
        if (c->nloops > 0) emit_jmp(c, "jmp", c->loops[c->nloops - 1].brk);
        else cc_err(c, "break outside loop");
        return;
    }
    if (tk_kw(c, KW_CONTINUE)) {
        tk_next(c);
        if (tk_op(c, ";")) tk_next(c);
        if (c->nloops > 0) emit_jmp(c, "jmp", c->loops[c->nloops - 1].cont);
        else cc_err(c, "continue outside loop");
        return;
    }
    if (tk_kw(c, KW_RETURN)) {
        tk_next(c);
        gen_expr(c);
        if (tk_op(c, ";")) tk_next(c);
        oput(c, "leave\nret\n");
        return;
    }
    gen_expr(c);
    if (tk_op(c, ";")) tk_next(c);
}

/* ---------- function ---------- */
static void gen_function(cc_ctx *c, const char *fname) {
    uint32_t nsym_save = c->nsym;
    uint32_t nloc_save = c->nlocals;
    c->nloops = 0;                    /* loop context does not cross functions */
    oput(c, "global "); oput(c, fname); oput(c, "\n");
    oput(c, fname); oput(c, ":\n");
    oput(c, "push ebp\nmov ebp, esp\n");
    if (tk_op(c, "(")) tk_next(c);
    uint32_t nparams = 0;
    if (!tk_op(c, ")")) {
        for (;;) {
            if (tk_kw(c, KW_INT)) tk_next(c);
            if (tk_id(c)) {
                const tok *pt = &c->toks[c->ti];
                uint32_t nl = 0;
                while (nl < 23 && c->src[pt->a + nl] && is_idc(c->src[pt->a + nl])) nl++;
                cc_add(c, c->src + pt->a, nl, 1, (int32_t)(8 + (int32_t)nparams * 4));
                nparams++;
                tk_next(c);
            }
            if (tk_op(c, ",")) { tk_next(c); continue; }
            break;
        }
    }
    if (tk_op(c, ")")) tk_next(c);
    if (tk_op(c, "{")) tk_next(c);
    /* local declarations then statements */
    while (!c->failed && c->ti < c->ntoks && !tk_op(c, "}")) {
        if (tk_kw(c, KW_INT)) {
            tk_next(c);
            while (!c->failed && c->ti < c->ntoks && !tk_op(c, ";")) {
                if (tk_id(c)) {
                    const tok *vt = &c->toks[c->ti];
                    uint32_t nl = 0;
                    while (nl < 23 && c->src[vt->a + nl] && is_idc(c->src[vt->a + nl])) nl++;
                    cc_add(c, c->src + vt->a, nl, 1, (int32_t)(-(int32_t)(c->nlocals + 1) * 4));
                    c->nlocals++;
                    tk_next(c);
                }
                if (tk_op(c, ",")) { tk_next(c); continue; }
                break;
            }
            if (tk_op(c, ";")) tk_next(c);
            continue;
        }
        gen_stmt(c);
    }
    if (tk_op(c, "}")) tk_next(c);
    oput(c, "leave\nret\n");
    c->nsym = nsym_save;   /* drop locals + params of this function */
    c->nlocals = nloc_save;
}

/* ---------- main entry ---------- */
int tool_cc(const char *in, const char *out) {
    uint32_t srclen;
    uint8_t *src = read_file(in, &srclen, 0);
    if (!src) return -1;
    /* cc_ctx is ~40 KB (toks/syms/str_pool); the CE stack is only 8 KiB,
     * so keep it in .bss rather than on the stack. Single-shot per run. */
    static cc_ctx c;
    memset(&c, 0, sizeof(c));
    c.src = (const char *)src;
    c.len = srclen;
    cc_lex(&c);
    c.ti = 0;
    /* __ce_api is an API-table slot provided by the CatOS loader; declare
     * it extern so the linker allocates a slot and sets api_off correctly. */
    oput(&c, "extern __ce_api\n");
    int first_fn = 1;
    while (c.ti + 1 < c.ntoks && !c.failed) {   /* exclude eof sentinel */
        if (tk_kw(&c, KW_INT)) {
            tk_next(&c);
            if (tk_id(&c)) {
                const tok *ft = &c.toks[c.ti];
                uint32_t nl = 0;
                while (nl < 23 && c.src[ft->a + nl] && is_idc(c.src[ft->a + nl])) nl++;
                char fname[24];
                uint32_t k;
                for (k = 0; k < nl && k < 23; k++) fname[k] = c.src[ft->a + k];
                fname[k] = 0;
                tk_next(&c);
                if (c.ti < c.ntoks && c.toks[c.ti].kind == 3 && c.src[c.toks[c.ti].a] == '(') {
                    if (first_fn) {
                        if (!id_eq_ci(&c, ft->a, nl, "main")) {
                            cc_err(&c, "first function must be main");
                            break;
                        }
                        first_fn = 0;
                    }
                    gen_function(&c, fname);
                } else {
                    /* global: int g; or int g = N; */
                    cc_add(&c, c.src + ft->a, nl, 2, 0);
                    if (tk_op(&c, "=")) {
                        tk_next(&c);
                        const tok *vt = &c.toks[c.ti];
                        if (vt->kind == 0) {
                            if (c.nginit < MAX_GINIT) {
                                c.ginit[c.nginit].gid = c.nglobals - 1;
                                c.ginit[c.nginit].val = vt->ival;
                                c.nginit++;
                            }
                            tk_next(&c);
                        }
                    }
                    if (tk_op(&c, ";")) tk_next(&c);
                }
            }
        } else {
            cc_err(&c, "top-level syntax error");
            break;
        }
    }
    /* tail: initialized globals + string data */
    if (!c.failed) {
        for (uint32_t i = 0; i < c.nginit; i++) {
            oput(&c, "G"); oputn(&c, (int32_t)c.ginit[i].gid);
            oput(&c, " dd "); oputn(&c, c.ginit[i].val); oput(&c, "\n");
        }
        for (uint32_t i = 0; i < c.nstrs; i++) {
            uint32_t start = c.strs[i].start;
            oput(&c, "S"); oputn(&c, (int32_t)i);
            oput(&c, ": db ");
            uint32_t j = start;
            while (j < c.str_pool_len && c.str_pool[j]) {
                char ch = c.str_pool[j];
                oput(&c, "0");
                oputn(&c, (int32_t)ch);
                oput(&c, ",");
                j++;
            }
            oput(&c, "0\n");
        }
    }
    api()->free(src);
    if (c.failed) { if (c.out) api()->free(c.out); return -1; }
    int rc = api()->save(out, c.out, c.out_len);
    if (c.out) api()->free(c.out);
    if (rc < 0) { err_set("cannot write .s"); tool_error("", 0, 0); return -1; }
    api()->write("gcc: wrote ");
    api()->write(out);
    api()->write(" (");
    api()->print_int((int)c.out_len);
    api()->write(" bytes)\n");
    return 0;
}
