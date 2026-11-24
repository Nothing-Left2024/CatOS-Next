/* measure.c - measure cc_ctx footprint to check against the tool.ce bss cap. */
#include <stdio.h>
#include <stdint.h>
#include "../ce_abi.h"
#include "obj.h"
#include "ggcc.c"

catos_api_t *__ce_api;

int main(void) {
    printf("sizeof(cc_ctx) = %u bytes (0x%x)\n",
           (unsigned)sizeof(cc_ctx), (unsigned)sizeof(cc_ctx));
    printf("sizeof(tok)=%u  sizeof(csym)=%u\n",
           (unsigned)sizeof(tok), (unsigned)sizeof(csym));
    printf("toks[%d] = %u bytes; syms[%d] = %u bytes\n",
           MAX_TOK, MAX_TOK * (unsigned)sizeof(tok),
           MAX_SYM, MAX_SYM * (unsigned)sizeof(csym));
    printf("str_pool=%u strs=%u ginit=%u\n",
           (unsigned)STR_POOL, MAX_STRS * 8u, MAX_GINIT * 8u);
    return 0;
}
