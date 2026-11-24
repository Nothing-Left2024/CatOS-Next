/* tool/asm.c - tiny i386 32-bit assembler ("nasm" subset) for CatOS.
 *
 * Supported:
 *   instructions: mov add sub and or xor cmp test lea inc dec not neg mul
 *                 div imul idiv shl shr sar push pop pushad popad int
 *                 cli sti hlt nop cdq cwd movzx movsx ret jmp call
 *                 je jne jz jnz jg jge jl jle ja jae jb jbe js jns jo jno
 *   operand forms: r32,r8, imm32/imm8, [mem] with
 *                 [reg], [reg+disp], [reg+reg*scale], [label], [disp32]
 *   directives:   bits 32, org, db/dw/dd/dq, resb/resw/resd,
 *                 global <name>, extern <name>, entry <name>, label:
 *
 * Output: a CTO1 object file (see obj.h).  Every symbol/relocation is
 * resolved by the in-guest ld when it links the .ce.  The entry label
 * must sit at offset 0 of the first object passed to ld.
 */
#include "../ce_abi.h"
#include <string.h>
#include "obj.h"
#include "common.c"

int link_objs(obj_file *objs, uint32_t nobj, const char *out_path);

/* ------------------------------------------------------------------ */
/* tokenizer                                                           */
/* ------------------------------------------------------------------ */

typedef struct asm_ctx {
    obj_file o;
    const char *src;
    uint32_t pos, len;
    uint32_t here;            /* current code offset */
    int line;
    int failed;
} asm_ctx;

static char lc[32];           /* lowercase name scratch */

static int is_idc(int c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
}

static void skip_ws(asm_ctx *c) {
    while (c->pos < c->len) {
        char ch = c->src[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r') { c->pos++; continue; }
        if (ch == ';') { while (c->pos < c->len && c->src[c->pos] != '\n') c->pos++; continue; }
        if (ch == '\n') { c->line++; c->pos++; continue; }
        break;
    }
}

/* skip spaces/tabs/CR only, never a newline */
static void skip_inline_ws(asm_ctx *c) {
    while (c->pos < c->len) {
        char ch = c->src[c->pos];
        if (ch == ' ' || ch == '\t' || ch == '\r') { c->pos++; continue; }
        break;
    }
}

/* in-line peek: does NOT cross a newline, so a no-operand instruction
 * (ret etc.) never swallows the next line's first token as an operand. */
static int peek(asm_ctx *c) {
    uint32_t p = c->pos;
    while (p < c->len && (c->src[p] == ' ' || c->src[p] == '\t' || c->src[p] == '\r')) p++;
    if (p < c->len && c->src[p] != '\n' && c->src[p] != 0) return c->src[p];
    return 0;
}

static int name_next(asm_ctx *c, char *out, int max) {
    skip_ws(c);
    if (c->pos >= c->len || !is_idc(c->src[c->pos])) return -1;
    int n = 0;
    while (c->pos < c->len && is_idc(c->src[c->pos]) && n < max - 1) {
        char ch = c->src[c->pos++];
        out[n++] = (ch >= 'A' && ch <= 'Z') ? (char)(ch + 32) : ch;
    }
    out[n] = 0;
    return 0;
}

/* parse a numeric / label expression.  Returns 0 on success; on success
 * *imm has the value and *is_label / *sym describe a label reference. */
static int expr_next(asm_ctx *c, uint32_t *imm, int *is_label, uint32_t *sym) {
    skip_ws(c);
    *is_label = 0;
    int neg = 0;
    if (c->pos < c->len && c->src[c->pos] == '-') { neg = 1; c->pos++; }
    uint32_t v = 0;
    if (c->pos < c->len && c->src[c->pos] == '\'') {
        /* char literal */
        c->pos++;
        if (c->pos < c->len) { v = (uint8_t)c->src[c->pos]; c->pos++; }
        if (c->pos < c->len && c->src[c->pos] == '\'') c->pos++;
    } else if (c->pos + 1 < c->len && c->src[c->pos] == '0' &&
               (c->src[c->pos+1] == 'x' || c->src[c->pos+1] == 'X')) {
        c->pos += 2;
        while (c->pos < c->len) {
            char ch = c->src[c->pos];
            int d;
            if (ch >= '0' && ch <= '9') d = ch - '0';
            else if (ch >= 'a' && ch <= 'f') d = ch - 'a' + 10;
            else if (ch >= 'A' && ch <= 'F') d = ch - 'A' + 10;
            else break;
            v = (v << 4) | (uint32_t)d;
            c->pos++;
        }
    } else if (c->pos < c->len && c->src[c->pos] >= '0' && c->src[c->pos] <= '9') {
        while (c->pos < c->len && c->src[c->pos] >= '0' && c->src[c->pos] <= '9') {
            v = v * 10 + (uint32_t)(c->src[c->pos] - '0');
            c->pos++;
        }
    } else {
        /* label reference (possibly followed by +- const) */
        char nm[32];
        if (name_next(c, nm, 32) != 0) return -1;
        uint32_t s = obj_find_sym(&c->o, nm);
        if (s == 0xFFFFFFFFu) {
            /* not yet defined: may be a global in this module or extern */
            s = obj_add_sym(&c->o, nm, SYM_GLOBAL, 0);
            if (s == 0xFFFFFFFFu) return -1;
        }
        *is_label = 1;
        *sym = s;
        v = 0;
        if (c->pos < c->len && (c->src[c->pos] == '+' || c->src[c->pos] == '-')) {
            int sgn = (c->src[c->pos] == '+') ? 1 : -1;
            c->pos++;
            uint32_t k;
            int il2, s2;
            if (expr_next(c, &k, &il2, &s2) != 0) return -1;
            v = (sgn > 0) ? k : (uint32_t)(0 - k);
        }
    }
    if (neg) v = (uint32_t)(0 - v);
    *imm = v;
    return 0;
}

/* ------------------------------------------------------------------ */
/* operands                                                            */
/* ------------------------------------------------------------------ */

#define OP_REG   1
#define OP_REG8  2
#define OP_IMM   3
#define OP_MEM   4

typedef struct operand {
    int      type;
    int      reg;            /* 0..7 for OP_REG/OP_REG8 */
    uint32_t imm;
    int      has_label;      /* imm holds label offset to add, sym set */
    uint32_t sym;
    /* memory fields */
    int      m_base;         /* -1 = none */
    int      m_index;        /* -1 = none */
    int      m_scale;        /* 1/2/4/8 */
    uint32_t m_disp;
    int      m_disp_label;   /* displacement is a label */
    uint32_t m_sym;
    int      m_no_base;      /* pure disp32 (m_base=-1 && m_index=-1) */
} operand;

static const struct regtab {
    const char *name;
    int  is8;
    int  num;
} regtab[] = {
    {"al",1,0},{"cl",1,1},{"dl",1,2},{"bl",1,3},
    {"ah",1,4},{"ch",1,5},{"dh",1,6},{"bh",1,7},
    {"eax",0,0},{"ecx",0,1},{"edx",0,2},{"ebx",0,3},
    {"esp",0,4},{"ebp",0,5},{"esi",0,6},{"edi",0,7},
    {0,0,0}
};

static int reg_next(asm_ctx *c, int *is8, int *num) {
    skip_ws(c);
    int save = (int)c->pos;
    char nm[32];
    if (name_next(c, nm, 32) != 0) { c->pos = (uint32_t)save; return -1; }
    for (int i = 0; regtab[i].name; i++) {
        int k = 0;
        while (regtab[i].name[k] && regtab[i].name[k] == nm[k]) k++;
        if (regtab[i].name[k] == 0 && nm[k] == 0) {
            *is8 = regtab[i].is8; *num = regtab[i].num;
            return 0;
        }
    }
    c->pos = (uint32_t)save;
    return -1;
}

static int operand_next(asm_ctx *c, operand *op) {
    skip_ws(c);
    if (c->pos >= c->len) return -1;
    int save = (int)c->pos;
    if (c->src[c->pos] == '[') {
        c->pos++;
        op->type = OP_MEM;
        op->m_base = -1; op->m_index = -1; op->m_scale = 1;
        op->m_disp = 0; op->m_disp_label = 0; op->m_sym = 0;
        op->m_no_base = 0;
        /* first term */
        int is8, num;
        if (reg_next(c, &is8, &num) == 0 && !is8) {
            op->m_base = num;
            /* look for + reg*scale or +/- disp */
            skip_ws(c);
            if (c->pos < c->len && c->src[c->pos] == '+') {
                c->pos++;
                if (reg_next(c, &is8, &num) == 0 && !is8) {
                    op->m_index = num;
                    skip_ws(c);
                    if (c->pos < c->len && c->src[c->pos] == '*') {
                        c->pos++;
                        uint32_t sc; int il, s2;
                        if (expr_next(c, &sc, &il, &s2) != 0) return -1;
                        op->m_scale = (int)sc;
                    }
                } else {
                    /* reg + disp (number or label); reg_next already
                     * consumed the reg attempt, so parse disp from here */
                    uint32_t d; int il, s2;
                    if (expr_next(c, &d, &il, &s2) != 0) return -1;
                    op->m_disp = d;
                    if (il) { op->m_disp_label = 1; op->m_sym = s2; }
                }
            } else if (c->pos < c->len && c->src[c->pos] == '-') {
                c->pos++;
                uint32_t d; int il, s2;
                if (expr_next(c, &d, &il, &s2) != 0) return -1;
                op->m_disp = (uint32_t)(0 - d);
                if (il) { op->m_disp_label = 1; op->m_sym = s2; }
            }
        } else {
            /* not a reg: disp32 (label or number) */
            uint32_t d; int il, s2;
            if (expr_next(c, &d, &il, &s2) != 0) return -1;
            op->m_disp = d;
            if (il) { op->m_disp_label = 1; op->m_sym = s2; }
            op->m_no_base = 1;
        }
        if (c->pos >= c->len || c->src[c->pos] != ']') return -1;
        c->pos++;
        return 0;
    }
    /* reg? */
    int is8, num;
    if (reg_next(c, &is8, &num) == 0) {
        op->type = is8 ? OP_REG8 : OP_REG;
        op->reg = num;
        return 0;
    }
    /* imm / label */
    uint32_t v; int il, s2;
    if (expr_next(c, &v, &il, &s2) != 0) { c->pos = (uint32_t)save; return -1; }
    op->type = OP_IMM;
    op->imm = v;
    op->has_label = il;
    op->sym = s2;
    return 0;
}

/* ------------------------------------------------------------------ */
/* code emission                                                       */
/* ------------------------------------------------------------------ */

static void emit(asm_ctx *c, uint8_t b) {
    if (c->failed) return;
    if (c->here >= TOOL_MAX_CODE) { err_set("code too big"); tool_error("", 0, 0); c->failed = 1; return; }
    c->o.code[c->here++] = b;
}
static void emit32(asm_ctx *c, uint32_t v) {
    emit(c, (uint8_t)(v & 0xFF));
    emit(c, (uint8_t)((v >> 8) & 0xFF));
    emit(c, (uint8_t)((v >> 16) & 0xFF));
    emit(c, (uint8_t)((v >> 24) & 0xFF));
}
static void emit16(asm_ctx *c, uint16_t v) {
    emit(c, (uint8_t)(v & 0xFF));
    emit(c, (uint8_t)((v >> 8) & 0xFF));
}

/* encode modrm/sib for a memory operand; reg_field = 3-bit reg in modrm */
static void emit_mem(asm_ctx *c, operand *m, int reg_field) {
    if (m->m_base == -1 && m->m_index == -1) {
        /* disp32 only */
        emit(c, (uint8_t)(0x05 | (reg_field << 3)));
        uint32_t d = m->m_disp;
        if (m->m_disp_label) {
            obj_add_rel(&c->o, c->here, m->m_sym, REL_ABS32, 0);
        }
        emit32(c, d);
        return;
    }
    if (m->m_index != -1 && m->m_base == -1) {
        /* index only (no base): SIB with base=101 -> disp32 required */
        uint8_t sib = (uint8_t)((m->m_scale == 8 ? 3 : (m->m_scale == 4 ? 2 : (m->m_scale == 2 ? 1 : 0))) << 6) |
                      (uint8_t)((m->m_index & 7) << 3) | 5;
        emit(c, (uint8_t)(0x04 | (reg_field << 3)));
        emit(c, sib);
        if (m->m_disp_label) obj_add_rel(&c->o, c->here, m->m_sym, REL_ABS32, 0);
        emit32(c, m->m_disp);
        return;
    }
    /* base (+ index) */
    int use_sib = (m->m_index != -1) || (m->m_base == 4);
    if (!use_sib) {
        int mod;
        if (m->m_disp == 0 && m->m_base != 5 && !m->m_disp_label) mod = 0;
        else if (m->m_disp_label || (int32_t)m->m_disp < -128 || (int32_t)m->m_disp > 127) mod = 2;
        else mod = 1;
        emit(c, (uint8_t)((mod << 6) | (reg_field << 3) | (m->m_base & 7)));
        if (mod == 1) emit(c, (uint8_t)(m->m_disp & 0xFF));
        else if (mod == 2) {
            if (m->m_disp_label) obj_add_rel(&c->o, c->here, m->m_sym, REL_ABS32, 0);
            emit32(c, m->m_disp);
        }
        return;
    }
    /* SIB */
    int scale = (m->m_scale == 8 ? 3 : (m->m_scale == 4 ? 2 : (m->m_scale == 2 ? 1 : 0)));
    int base = (m->m_base == -1) ? 5 : (m->m_base & 7);
    int idx  = (m->m_index == -1) ? 4 : (m->m_index & 7);
    uint8_t sib = (uint8_t)((scale << 6) | (idx << 3) | base);
    int mod;
    if (m->m_disp == 0 && base != 5 && !m->m_disp_label) mod = 0;
    else if (m->m_disp_label || (int32_t)m->m_disp < -128 || (int32_t)m->m_disp > 127) mod = 2;
    else mod = 1;
    emit(c, (uint8_t)((mod << 6) | (reg_field << 3) | 4));
    emit(c, sib);
    if (mod == 1) emit(c, (uint8_t)(m->m_disp & 0xFF));
    else if (mod == 2) {
        if (m->m_disp_label) obj_add_rel(&c->o, c->here, m->m_sym, REL_ABS32, 0);
        emit32(c, m->m_disp);
    }
}

/* emit a register/memory as the rm operand */
static void emit_rm(asm_ctx *c, operand *op, int reg_field) {
    if (op->type == OP_MEM) emit_mem(c, op, reg_field);
    else emit(c, (uint8_t)(0xC0 | (reg_field << 3) | (op->reg & 7)));
}

/* emit imm of a given width; record abs32 reloc if label */
static void emit_imm(asm_ctx *c, operand *op, int width) {
    if (op->has_label && width == 4) obj_add_rel(&c->o, c->here, op->sym, REL_ABS32, 0);
    if (width == 1) emit(c, (uint8_t)(op->imm & 0xFF));
    else emit32(c, op->imm);
}

/* ------------------------------------------------------------------ */
/* instructions                                                        */
/* ------------------------------------------------------------------ */

typedef void (*instr_fn)(asm_ctx *c, operand *a, operand *b);

static void i_mov(asm_ctx *c, operand *a, operand *b) {
    if (a->type == OP_REG && b->type == OP_REG)   { emit(c,0x89); emit_rm(c,a,b->reg); }
    else if (a->type == OP_REG && b->type == OP_IMM) { emit(c,(uint8_t)(0xB8|a->reg)); emit_imm(c,b,4); }
    else if (a->type == OP_REG && b->type == OP_MEM) { emit(c,0x8B); emit_rm(c,b,a->reg); }
    else if (a->type == OP_MEM && b->type == OP_REG) { emit(c,0x89); emit_rm(c,a,b->reg); }
    else if (a->type == OP_MEM && b->type == OP_IMM) { emit(c,0xC7); emit_rm(c,a,0); emit_imm(c,b,4); }
    else if (a->type == OP_REG8 && b->type == OP_REG8) { emit(c,0x8A); emit_rm(c,a,b->reg); }
    else if (a->type == OP_REG8 && b->type == OP_IMM) { emit(c,(uint8_t)(0xB0|a->reg)); emit_imm(c,b,1); }
    else if (a->type == OP_REG8 && b->type == OP_MEM) { emit(c,0x8A); emit_rm(c,b,a->reg); }
    else if (a->type == OP_MEM && b->type == OP_REG8) { emit(c,0x88); emit_rm(c,a,b->reg); }
    else { err_set("bad mov operands"); tool_error("",0,0); c->failed = 1; }
}
static void i_movzx(asm_ctx *c, operand *a, operand *b) {
    if (a->type != OP_REG || (b->type != OP_REG8 && b->type != OP_MEM)) { err_set("bad movzx"); tool_error("",0,0); c->failed=1; return; }
    emit(c,0x0F); emit(c,0xB6); emit_rm(c,b,a->reg);
}
static void i_movsx(asm_ctx *c, operand *a, operand *b) {
    if (a->type != OP_REG || (b->type != OP_REG8 && b->type != OP_MEM)) { err_set("bad movsx"); tool_error("",0,0); c->failed=1; return; }
    emit(c,0x0F); emit(c,0xBE); emit_rm(c,b,a->reg);
}

/* generic ALU: opcodes for rm,reg / rm,imm / reg,rm */
static void alu(asm_ctx *c, operand *a, operand *b, uint8_t rmreg, uint8_t rmimm, uint8_t regrm, uint8_t imm8ext) {
    if (a->type == OP_REG && b->type == OP_REG)      { emit(c,rmreg); emit_rm(c,a,b->reg); }
    else if (a->type == OP_REG && b->type == OP_MEM) { emit(c,regrm); emit_rm(c,b,a->reg); }
    else if (a->type == OP_MEM && b->type == OP_REG) { emit(c,rmreg); emit_rm(c,a,b->reg); }
    else if ((a->type == OP_REG || a->type == OP_MEM) && b->type == OP_IMM) {
        if (!b->has_label && (int32_t)b->imm >= -128 && (int32_t)b->imm <= 127) {
            emit(c,0x83); emit_rm(c,a,imm8ext); emit(c,(uint8_t)(b->imm & 0xFF));
        } else {
            emit(c,rmimm); emit_rm(c,a,imm8ext); emit_imm(c,b,4);
        }
    }
    else { err_set("bad alu operands"); tool_error("",0,0); c->failed=1; }
}
static void i_add(asm_ctx *c, operand *a, operand *b) { alu(c,a,b,0x01,0x81,0x03,0); }
static void i_sub(asm_ctx *c, operand *a, operand *b) { alu(c,a,b,0x29,0x81,0x2B,5); }
static void i_and(asm_ctx *c, operand *a, operand *b) { alu(c,a,b,0x21,0x81,0x23,4); }
static void i_or (asm_ctx *c, operand *a, operand *b) { alu(c,a,b,0x09,0x81,0x0B,1); }
static void i_xor(asm_ctx *c, operand *a, operand *b) { alu(c,a,b,0x31,0x81,0x33,6); }
static void i_cmp(asm_ctx *c, operand *a, operand *b) { alu(c,a,b,0x39,0x81,0x3B,7); }

static void i_test(asm_ctx *c, operand *a, operand *b) {
    if (a->type == OP_REG && b->type == OP_REG) { emit(c,0x85); emit_rm(c,a,b->reg); }
    else if ((a->type == OP_REG || a->type == OP_MEM) && b->type == OP_IMM) {
        emit(c,0xF7); emit_rm(c,a,0); emit_imm(c,b,4);
    }
    else { err_set("bad test"); tool_error("",0,0); c->failed=1; }
}

static void un_op(asm_ctx *c, operand *a, uint8_t ext) {
    if (a->type != OP_REG && a->type != OP_MEM) { err_set("bad operand"); tool_error("",0,0); c->failed=1; return; }
    emit(c,0xF7); emit_rm(c,a,ext);
}
static void i_inc(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,0); }
static void i_dec(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,1); }
static void i_not(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,2); }
static void i_neg(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,3); }
static void i_mul(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,4); }
static void i_imul(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,5); }
static void i_div(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,6); }
static void i_idiv(asm_ctx *c, operand *a, operand *b) { (void)b; un_op(c,a,7); }

static void i_shift(asm_ctx *c, operand *a, operand *b, uint8_t ext) {
    if (a->type != OP_REG && a->type != OP_MEM) { err_set("bad shift"); tool_error("",0,0); c->failed=1; return; }
    if (b->type == OP_REG && b->reg == 1) {           /* cl */
        emit(c,0xD3); emit_rm(c,a,ext);
    } else if (b->type == OP_IMM) {
        emit(c,0xC1); emit_rm(c,a,ext); emit(c,(uint8_t)(b->imm & 0xFF));
    } else { err_set("bad shift count"); tool_error("",0,0); c->failed=1; }
}
static void i_shl(asm_ctx *c, operand *a, operand *b) { i_shift(c,a,b,4); }
static void i_shr(asm_ctx *c, operand *a, operand *b) { i_shift(c,a,b,5); }
static void i_sar(asm_ctx *c, operand *a, operand *b) { i_shift(c,a,b,7); }

static void i_lea(asm_ctx *c, operand *a, operand *b) {
    if (a->type != OP_REG || b->type != OP_MEM) { err_set("bad lea"); tool_error("",0,0); c->failed=1; return; }
    emit(c,0x8D); emit_rm(c,b,a->reg);
}

static void i_push(asm_ctx *c, operand *a, operand *b) {
    (void)b;
    if (a->type == OP_REG) { emit(c,(uint8_t)(0x50|a->reg)); }
    else if (a->type == OP_IMM) {
        if (!a->has_label && (int32_t)a->imm >= -128 && (int32_t)a->imm <= 127) { emit(c,0x6A); emit(c,(uint8_t)(a->imm & 0xFF)); }
        else { emit(c,0x68); emit_imm(c,a,4); }
    }
    else { err_set("bad push"); tool_error("",0,0); c->failed=1; }
}
static void i_pop(asm_ctx *c, operand *a, operand *b) {
    (void)b;
    if (a->type != OP_REG) { err_set("bad pop"); tool_error("",0,0); c->failed=1; return; }
    emit(c,(uint8_t)(0x58|a->reg));
}

static void i_pushad(asm_ctx *c, operand *a, operand *b) { (void)a;(void)b; emit(c,0x60); }
static void i_popad(asm_ctx *c, operand *a, operand *b)  { (void)a;(void)b; emit(c,0x61); }
static void i_cli(asm_ctx *c, operand *a, operand *b)    { (void)a;(void)b; emit(c,0xFA); }
static void i_sti(asm_ctx *c, operand *a, operand *b)    { (void)a;(void)b; emit(c,0xFB); }
static void i_hlt(asm_ctx *c, operand *a, operand *b)    { (void)a;(void)b; emit(c,0xF4); }
static void i_nop(asm_ctx *c, operand *a, operand *b)    { (void)a;(void)b; emit(c,0x90); }
static void i_cdq(asm_ctx *c, operand *a, operand *b)    { (void)a;(void)b; emit(c,0x99); }
static void i_cwd(asm_ctx *c, operand *a, operand *b)    { (void)a;(void)b; emit(c,0x99); }

static void i_int(asm_ctx *c, operand *a, operand *b) {
    (void)b;
    if (a->type != OP_IMM) { err_set("bad int"); tool_error("",0,0); c->failed=1; return; }
    emit(c,0xCD); emit(c,(uint8_t)(a->imm & 0xFF));
}

static void i_ret(asm_ctx *c, operand *a, operand *b) {
    (void)b;
    if (a->type == OP_NONE || (a->type == OP_IMM && a->imm == 0)) { emit(c,0xC3); }
    else if (a->type == OP_IMM) { emit(c,0xC2); emit16(c,(uint16_t)(a->imm & 0xFFFF)); }
    else { err_set("bad ret"); tool_error("",0,0); c->failed=1; }
}

/* jump/call to label, reg or [mem].  Target may be forward (unknown yet). */
static void branch(asm_ctx *c, uint8_t op8, uint8_t op32, operand *t) {
    if (t->type == OP_MEM) {
        emit(c, 0xFF);              /* FF /2 call, FF /4 jmp */
        int ext = (op8 == 0xE9) ? 4 : 2;
        emit_rm(c, t, (uint8_t)ext);
        return;
    }
    if (t->type == OP_REG) {        /* call reg: FF D0+r ; jmp reg: FF E0+r */
        emit(c, 0xFF);
        emit(c, (uint8_t)(0xC0 | ((op32 == 0xFF && op8 == 0xE9 ? 4 : 2) << 3) | (t->reg & 7)));
        return;
    }
    if (t->type != OP_IMM || !t->has_label) { err_set("bad jump target"); tool_error("",0,0); c->failed=1; return; }
    uint32_t sym = t->sym;
    obj_sym *s = &c->o.syms[sym];
    /* if the target symbol is already defined inside this module (value
     * non-zero) we can compute the displacement now; otherwise record a
     * rel32 reloc (a GLOBAL symbol with value 0 is a forward reference
     * that will be defined later in the same file). */
    if (!(s->flags & SYM_EXTERN) && (s->flags & SYM_GLOBAL) && s->value != 0) {
        int32_t disp = (int32_t)s->value - (int32_t)(c->here + 2);
        if (disp >= -128 && disp <= 127 && op8) {
            emit(c, op8); emit(c,(uint8_t)(disp & 0xFF));
            return;
        }
        emit(c, op32);
        emit32(c, (uint32_t)((int32_t)s->value - (int32_t)(c->here + 5))); /* rel32: E8/E9 are 5 bytes */
        return;
    }
    /* extern / unknown: emit rel32 reloc (E8/E9 = 5 bytes); record the
     * reloc BEFORE emitting the opcode so r->off points at the opcode and
     * ld's patch target-(base+off+len) yields the right displacement. */
    obj_add_rel(&c->o, c->here, sym, REL_REL32, 5);
    emit(c, op32);
    emit32(c, 0);
}

static void i_jmp(asm_ctx *c, operand *a, operand *b) { (void)b; branch(c,0xEB,0xE9,a); }
static void i_call(asm_ctx *c, operand *a, operand *b) { (void)b; branch(c,0,0xE8,a); }

static const struct jcc_entry { const char *name; uint8_t cc; } jcc_table[] = {
    {"jo",0},{"jno",1},{"jb",2},{"jc",2},{"jnae",2},{"jae",3},{"jnc",3},{"jnb",3},
    {"je",4},{"jz",4},{"jne",5},{"jnz",5},{"jbe",6},{"jna",6},{"ja",7},{"jnbe",7},
    {"js",8},{"jns",9},{"jp",10},{"jpe",10},{"jnp",11},{"jpo",11},
    {"jl",12},{"jnge",12},{"jge",13},{"jnl",13},{"jle",14},{"jng",14},
    {"jg",15},{"jnle",15},{0,0}
};

static void jcc(asm_ctx *c, operand *a, operand *b, uint8_t cc) {
    (void)b;
    if (a->type != OP_IMM || !a->has_label) { err_set("bad jump target"); tool_error("",0,0); c->failed=1; return; }
    obj_sym *s = &c->o.syms[a->sym];
    if (!(s->flags & SYM_EXTERN) && (s->flags & SYM_GLOBAL) && s->value != 0) {
        int32_t disp = (int32_t)s->value - (int32_t)(c->here + 2);
        if (disp >= -128 && disp <= 127) { emit(c,(uint8_t)(0x70|cc)); emit(c,(uint8_t)(disp & 0xFF)); return; }
        emit(c,0x0F); emit(c,(uint8_t)(0x80|cc));
        emit32(c, (uint32_t)((int32_t)s->value - (int32_t)(c->here + 6))); /* 0F 8x: 6 bytes */
        return;
    }
    emit(c,0x0F); emit(c,(uint8_t)(0x80|cc));
    obj_add_rel(&c->o, c->here - 2, a->sym, REL_REL32, 6);   /* 0F 8x disp32 = 6 bytes; off at 0F opcode */
    emit32(c, 0);
}

/* instruction table */
typedef struct instr_entry { const char *name; instr_fn fn; } instr_entry;
static void i_leave(asm_ctx *c, operand *a, operand *b);
static void i_sete(asm_ctx *c, operand *a, operand *b);
static void i_setne(asm_ctx *c, operand *a, operand *b);
static void i_setl(asm_ctx *c, operand *a, operand *b);
static void i_setg(asm_ctx *c, operand *a, operand *b);
static void i_setle(asm_ctx *c, operand *a, operand *b);
static void i_setge(asm_ctx *c, operand *a, operand *b);
static const instr_entry instrs[] = {
    {"mov",i_mov},{"movzx",i_movzx},{"movsx",i_movsx},
    {"add",i_add},{"sub",i_sub},{"and",i_and},{"or",i_or},{"xor",i_xor},
    {"cmp",i_cmp},{"test",i_test},
    {"inc",i_inc},{"dec",i_dec},{"not",i_not},{"neg",i_neg},
    {"mul",i_mul},{"imul",i_imul},{"div",i_div},{"idiv",i_idiv},
    {"shl",i_shl},{"shr",i_shr},{"sar",i_sar},
    {"lea",i_lea},
    {"push",i_push},{"pop",i_pop},{"pushad",i_pushad},{"popad",i_popad},
    {"int",i_int},{"cli",i_cli},{"sti",i_sti},{"hlt",i_hlt},{"nop",i_nop},
    {"cdq",i_cdq},{"cwd",i_cwd},{"ret",i_ret},{"jmp",i_jmp},{"call",i_call},
    {"leave",i_leave},
    {"sete",i_sete},{"setne",i_setne},{"setl",i_setl},{"setg",i_setg},
    {"setle",i_setle},{"setge",i_setge},
    {0,0}
};

/* leave: mov esp,ebp; pop ebp  (0xC9) */
static void i_leave(asm_ctx *c, operand *a, operand *b) {
    (void)a; (void)b;
    emit(c, 0xC9);
}

/* setcc r/m8: 0F 9x /r  (cc in opcode, modrm mod=11 rm=8bit reg) */
#define SETCC_FN(fn_, cc_) \
static void fn_(asm_ctx *c, operand *a, operand *b) { \
    (void)b; \
    if ((a->type == OP_REG8 || a->type == OP_REG) && a->reg < 8) { \
        emit(c, 0x0F); emit(c, cc_); \
        emit(c, 0xC0 + a->reg); \
        return; \
    } \
    err_set("setcc needs an 8-bit register"); tool_error("",0,0); c->failed=1; \
}
SETCC_FN(i_sete,  0x94)
SETCC_FN(i_setne, 0x95)
SETCC_FN(i_setl,  0x9C)
SETCC_FN(i_setg,  0x9F)
SETCC_FN(i_setle, 0x9E)
SETCC_FN(i_setge, 0x9D)

/* ------------------------------------------------------------------ */
/* directives                                                          */
/* ------------------------------------------------------------------ */

static int directive(asm_ctx *c, const char *name) {
    /* data emissions */
    if (strcmp(name, "db") == 0 || strcmp(name, "dw") == 0 ||
        strcmp(name, "dd") == 0 || strcmp(name, "dq") == 0) {
        int w = (name[1] == 'b') ? 1 : (name[1] == 'w') ? 2 : (name[1] == 'd') ? 4 : 8;
        while (1) {
            skip_ws(c);
            if (c->pos < c->len && c->src[c->pos] == '"') {   /* string literal */
                c->pos++;
                while (c->pos < c->len && c->src[c->pos] != '"') {
                    char ch = c->src[c->pos++];
                    if (ch == '\\' && c->pos < c->len) {
                        char e = c->src[c->pos++];
                        if (e == 'n') ch = '\n';
                        else if (e == 't') ch = '\t';
                        else if (e == 'r') ch = '\r';
                        else if (e == '0') ch = 0;
                        else ch = e;
                    }
                    if (w == 1) emit(c, (uint8_t)ch);
                    else if (w == 2) emit16(c, (uint16_t)(uint8_t)ch);
                    else emit32(c, (uint32_t)(uint8_t)ch);
                }
                if (c->pos < c->len) c->pos++;   /* closing quote */
            } else {
                operand op;
                if (operand_next(c, &op) != 0) break;
                if (op.type == OP_IMM) {
                    uint32_t v = op.imm;
                    for (int i = 0; i < w; i++) emit(c,(uint8_t)((v >> (8*i)) & 0xFF));
                } else { err_set("bad db operand"); tool_error("",0,0); c->failed=1; return -1; }
            }
            skip_ws(c);
            if (c->pos >= c->len || c->src[c->pos] != ',') break;
            c->pos++;
        }
        return 0;
    }
    if (strcmp(name, "resb") == 0 || strcmp(name, "resw") == 0 ||
        strcmp(name, "resd") == 0) {
        operand op;
        if (operand_next(c, &op) != 0 || op.type != OP_IMM) return -1;
        uint32_t n = op.imm;
        uint32_t unit = (name[3] == 'b') ? 1 : (name[3] == 'w') ? 2 : 4;
        if (n > (TOOL_MAX_CODE - c->here) / unit) { err_set("res too big"); tool_error("",0,0); c->failed=1; return -1; }
        c->here += n * unit;
        return 0;
    }
    if (strcmp(name, "global") == 0) {
        char nm[32];
        if (name_next(c, nm, 32) != 0) return -1;
        uint32_t s = obj_find_sym(&c->o, nm);
        if (s == 0xFFFFFFFFu) s = obj_add_sym(&c->o, nm, 0, 0);
        c->o.syms[s].flags |= SYM_GLOBAL;
        return 0;
    }
    if (strcmp(name, "extern") == 0) {
        char nm[32];
        while (name_next(c, nm, 32) == 0) {
            uint32_t s = obj_find_sym(&c->o, nm);
            if (s == 0xFFFFFFFFu) s = obj_add_sym(&c->o, nm, SYM_EXTERN, 0);
            else c->o.syms[s].flags |= SYM_EXTERN;
            skip_ws(c);
            if (c->pos < c->len && c->src[c->pos] == ',') { c->pos++; continue; }
            break;
        }
        return 0;
    }
    if (strcmp(name, "entry") == 0) {
        char nm[32];
        if (name_next(c, nm, 32) != 0) return -1;
        uint32_t s = obj_find_sym(&c->o, nm);
        if (s == 0xFFFFFFFFu) s = obj_add_sym(&c->o, nm, 0, 0);
        c->o.syms[s].flags |= SYM_ENTRY;
        return 0;
    }
    /* ignored directives */
    if (strcmp(name, "bits") == 0 || strcmp(name, "org") == 0) {
        operand op;
        if (operand_next(c, &op) != 0) return 0;
        return 0;
    }
    return -1;
}

/* ------------------------------------------------------------------ */
/* line parsing / driver                                               */
/* ------------------------------------------------------------------ */

static void parse_line(asm_ctx *c) {
    skip_ws(c);
    if (c->pos >= c->len) return;
    /* labels */
    while (1) {
        int save = (int)c->pos;
        char nm[32];
        if (name_next(c, nm, 32) != 0) { c->pos = (uint32_t)save; break; }
        skip_ws(c);
        if (c->pos < c->len && c->src[c->pos] == ':') {
            c->pos++;
            uint32_t s = obj_find_sym(&c->o, nm);
            if (s == 0xFFFFFFFFu) s = obj_add_sym(&c->o, nm, SYM_GLOBAL, c->here);
            else {
                c->o.syms[s].flags |= SYM_GLOBAL;
                c->o.syms[s].value = c->here;
            }
            continue;
        }
        c->pos = (uint32_t)save;
        break;
    }
    skip_ws(c);
    if (c->pos >= c->len) return;
    char nm[32];
    if (name_next(c, nm, 32) != 0) return;
    skip_inline_ws(c);
    /* directive? */
    if (directive(c, nm) == 0) return;
    /* instruction */
    const instr_entry *e = instrs;
    while (e->name) {
        int k = 0;
        while (e->name[k] && e->name[k] == nm[k]) k++;
        if (e->name[k] == 0 && nm[k] == 0) break;
        e++;
    }
    operand a, b;
    a.type = OP_NONE; b.type = OP_NONE;
    int ln_a = c->line;
    if (peek(c) && c->src[c->pos] != '\n' && c->src[c->pos] != 0) {
        if (operand_next(c, &a) != 0) { err_set("bad operand"); tool_error("",0,0); c->failed=1; return; }
        skip_ws(c);
        if (c->pos < c->len && c->src[c->pos] == ',') {
            c->pos++;
            if (operand_next(c, &b) != 0) { err_set("bad operand"); tool_error("",0,0); c->failed=1; return; }
        } else {
            /* tolerate space-separated operands, but only while we are
             * still on the same line: skip_ws above may have crossed the
             * newline, and the next line's first token must not be
             * consumed as operand 2. */
            int save = (int)c->pos;
            if (c->line != ln_a) {
                b.type = OP_NONE;
            } else if (operand_next(c, &b) != 0) {
                c->pos = (uint32_t)save;
                b.type = OP_NONE;
            }
        }
    }
    /* jcc instructions (je, jne, ...) are not in the main table */
    if (!e->name) {
        const struct jcc_entry *j = jcc_table;
        while (j->name) {
            int k = 0;
            while (j->name[k] && j->name[k] == nm[k]) k++;
            if (j->name[k] == 0 && nm[k] == 0) break;
            j++;
        }
        if (!j->name) {
            api()->write("asm: unknown instr '");
            api()->write(nm);
            api()->write("' at line ");
            api()->print_int(c->line);
            api()->write("\n");
            err_set("unknown instruction"); tool_error("",0,0); c->failed=1;
            return;
        }
        jcc(c, &a, &b, j->cc);
        return;
    }
    /* dispatch */
    if (e->name[0] == 'j' && e->name[1] != 'm' && e->name[1] != 'n' &&
        e->name[1] != 'c' && e->name[1] != 'a' && e->name[1] != 'p' &&
        e->name[1] != 's' && e->name[1] != 'o') {
        /* find jcc */
        const struct jcc_entry *j = jcc_table;
        while (j->name) {
            int k = 0;
            while (j->name[k] && j->name[k] == nm[k]) k++;
            if (j->name[k] == 0 && nm[k] == 0) break;
            j++;
        }
        if (!j->name) { err_set("unknown instruction"); tool_error("",0,0); c->failed=1; return; }
        jcc(c, &a, &b, j->cc);
        return;
    }
    e->fn(c, &a, &b);
}

/* assemble <in> into obj_file *o; returns 0 on success, -1 on error */
static int assemble_file(const char *in, obj_file *o) {
    uint32_t srclen;
    uint8_t *src = read_file(in, &srclen, 0);
    if (!src) return -1;
    asm_ctx c;
    memset(&c, 0, sizeof(c));
    c.src = (const char *)src;
    c.len = srclen;
    /* skip UTF-8 BOM if present */
    if (c.len >= 3 && (uint8_t)c.src[0] == 0xEF && (uint8_t)c.src[1] == 0xBB && (uint8_t)c.src[2] == 0xBF) {
        c.src += 3; c.len -= 3;
    }
    c.o.code = (uint8_t *)api()->alloc(TOOL_MAX_CODE);
    c.o.syms = (obj_sym *)api()->alloc(sizeof(obj_sym) * TOOL_MAX_SYM);
    c.o.rels = (obj_rel *)api()->alloc(sizeof(obj_rel) * TOOL_MAX_REL);
    if (!c.o.code || !c.o.syms || !c.o.rels) {
        err_set("out of memory"); tool_error("",0,0);
        api()->free(src); return -1;
    }
    c.o.entry = 0xFFFFFFFFu;
    c.o.api_off = 0xFFFFFFFFu;
    c.line = 1;
    while (c.pos < c.len) {
        uint32_t before = c.pos;
        parse_line(&c);
        if (c.pos == before) {
            api()->write("asm: parser stuck at line ");
            api()->print_int(c.line);
            api()->write(" pos="); api()->print_int(c.pos);
            api()->write("/"); api()->print_int(c.len);
            api()->write(" rest=");
            for (int k = 0; k < 24 && (c.pos + k) < c.len; k++) {
                char ch = c.src[c.pos + k];
                if (ch == '\n') api()->write("\\n");
                else if (ch == '\r') api()->write("\\r");
                else if (ch == '\t') api()->write("\\t");
                else if (ch >= 32 && ch < 127) { api()->write(" "); api()->write(&ch); }
                else { api()->write("."); }
            }
            api()->write("\n");
            c.failed = 1;
            break;
        }
    }
    api()->free(src);
    if (c.failed) {
        api()->write("asm: error at line ");
        api()->print_int(c.line);
        api()->write("\n");
        api()->free(c.o.code); api()->free(c.o.syms); api()->free(c.o.rels);
        return -1;
    }
    c.o.code_size = c.here;
    /* if no entry was declared, auto-mark symbol at offset 0 as entry */
    if (c.o.entry == 0xFFFFFFFFu) {
        for (uint32_t i = 0; i < c.o.nsym; i++) {
            if ((c.o.syms[i].flags & SYM_GLOBAL) && c.o.syms[i].value == 0) {
                c.o.syms[i].flags |= SYM_ENTRY;
                c.o.entry = 0;
                break;
            }
        }
    }
    *o = c.o;
    return 0;
}

/* serialize obj_file in CTO1 format (mirror of ld.c obj_parse) */
#define OBJ_W32(v) do { \
    buf[p]     = (uint8_t)((v) & 0xFF); \
    buf[p + 1] = (uint8_t)(((v) >> 8) & 0xFF); \
    buf[p + 2] = (uint8_t)(((v) >> 16) & 0xFF); \
    buf[p + 3] = (uint8_t)(((v) >> 24) & 0xFF); \
    p += 4; } while (0)

static int write_obj(const char *path, const obj_file *o) {
    uint32_t len = 28u + o->nsym * 24u + o->nrel * 12u + o->code_size;
    uint8_t *buf = (uint8_t *)api()->alloc(len ? len : 1);
    if (!buf) { err_set("out of memory"); tool_error("",0,0); return -1; }
    uint32_t p = 0;
    OBJ_W32(OBJ_MAGIC); OBJ_W32(o->code_size); OBJ_W32(o->bss_size);
    OBJ_W32(o->entry); OBJ_W32(o->api_off);
    OBJ_W32(o->nsym); OBJ_W32(o->nrel);
    for (uint32_t i = 0; i < o->nsym; i++) {
        const obj_sym *s = &o->syms[i];
        for (int k = 0; k < 16; k++) buf[p++] = (uint8_t)s->name[k];
        buf[p++] = s->flags; buf[p++] = s->pad;
        buf[p++] = (uint8_t)(s->pad2 & 0xFF); buf[p++] = (uint8_t)(s->pad2 >> 8);
        OBJ_W32(s->value);
    }
    for (uint32_t i = 0; i < o->nrel; i++) {
        const obj_rel *r = &o->rels[i];
        OBJ_W32(r->off); OBJ_W32(r->sym);
        buf[p++] = r->type;
        buf[p++] = r->len;
        buf[p++] = 0; buf[p++] = 0;
    }
    for (uint32_t i = 0; i < o->code_size; i++) buf[p++] = o->code[i];
    int rc = api()->save(path, (const char *)buf, len);
    api()->free(buf);
    return rc;
}

/* nasm <in.asm> <out.o> - assemble to a CTO1 object file */
int tool_nasm(const char *in, const char *out) {
    obj_file o;
    memset(&o, 0, sizeof(o));
    if (assemble_file(in, &o) != 0) return -1;
    int rc = write_obj(out, &o);
    api()->free(o.code); api()->free(o.syms); api()->free(o.rels);
    if (rc < 0) { err_set("cannot write object"); tool_error("",0,0); return -1; }
    api()->write("nasm: wrote ");
    api()->write(out);
    api()->write(" (");
    api()->print_int((int)o.code_size);
    api()->write(" code bytes, ");
    api()->print_int((int)o.nsym);
    api()->write(" syms, ");
    api()->print_int((int)o.nrel);
    api()->write(" relocs)\n");
    return 0;
}

/* assemble + link in one step: quick path (also used by host tests) */
int tool_asm(const char *in, const char *out) {
    obj_file o;
    memset(&o, 0, sizeof(o));
    if (assemble_file(in, &o) != 0) return -1;
    int rc = link_objs(&o, 1, out);
    api()->free(o.code); api()->free(o.syms); api()->free(o.rels);
    return rc;
}
