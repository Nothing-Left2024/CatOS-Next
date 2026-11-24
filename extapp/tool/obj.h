/* tool/obj.h - CatOS Object Format ("CTO1") shared by asm / cc / ld
 *
 * A .o file produced inside CatOS by the asm (and later cc) tools and
 * consumed by ld.  Layout (all little-endian):
 *
 *   offset 0 : magic    u32  = 0x314F5443 ("CTO1")
 *   offset 4 : code_size u32 - bytes of code+rodata that follow
 *   offset 8 : bss_size  u32 - zeroed after code by the CE loader
 *   offset 12: entry     u32 - offset of entry point inside code (~0=none)
 *   offset 16: api_off   u32 - offset of the 4-byte __ce_api slot (~0)
 *   offset 20: nsym      u32
 *   offset 24: nrel      u32
 *   then     : symbols (16-byte name + flags u8 + value u32, padded to 20)
 *   then     : relocs (off u32 + sym u32 + type u8, padded to 12)
 *   then     : code bytes
 *
 * Symbol flags: 1=global (visible across .o), 2=extern (undefined, to be
 * resolved by ld), 4=entry (the program entry, must sit at offset 0 of the
 * linked image).  A symbol can be global+entry.
 *
 * Reloc types: 0=abs32 (patch 32-bit absolute address = sym.value +
 * CE_LOAD_BASE), 1=rel32 (patch signed 32-bit relative = target-(here+4)).
 */
#ifndef TOOL_OBJ_H
#define TOOL_OBJ_H

#include <stdint.h>

#define OBJ_MAGIC 0x314F5443u

#define SYM_GLOBAL 1u
#define SYM_EXTERN 2u
#define SYM_ENTRY  4u

#define REL_ABS32  0u
#define REL_REL32  1u

/* operand type: none (single-operand instructions) */
#define OP_NONE 0

typedef struct obj_sym {
    char     name[16];
    uint8_t  flags;
    uint8_t  pad;
    uint16_t pad2;
    uint32_t value;      /* offset within code (global) / 0 (extern) */
} obj_sym;

typedef struct obj_rel {
    uint32_t off;        /* offset inside code of the 4-byte field */
    uint32_t sym;        /* index into symbol table */
    uint8_t  type;       /* REL_ABS32 / REL_REL32 */
    uint8_t  len;        /* instruction length for REL_REL32 (5=E8/E9, 6=0F8x) */
    uint8_t  pad;
    uint8_t  pad2;
} obj_rel;

typedef struct obj_file {
    uint8_t  *code;      /* heap buffer, code_size bytes */
    uint32_t  code_size;
    uint32_t  bss_size;
    uint32_t  entry;
    uint32_t  api_off;
    obj_sym  *syms;
    uint32_t  nsym;
    obj_rel  *rels;
    uint32_t  nrel;
} obj_file;

/* maximum sizes the in-guest tools accept */
#define TOOL_MAX_SRC  (60u * 1024u)
#define TOOL_MAX_CODE (56u * 1024u)
#define TOOL_MAX_SYM  384
#define TOOL_MAX_REL  768

#endif
