#ifndef KSYM_H
#define KSYM_H

#include <stdint.h>

/* Kernel symbol table used to turn a fault EIP into `function+offset`.
 * The table itself is generated at build time (build/gen_ksym.py) from
 * the linked PE image, so it always matches the running kernel. */

typedef struct {
    uint32_t    addr;
    const char *name;
} ksym_ent_t;

/* Largest symbol with addr <= eip.  Returns NULL when eip is below the
 * first known symbol; *off receives the byte offset. */
const char *ksym_lookup(uint32_t eip, uint32_t *off);

/* Print "0x0010abcd <fat_write_file+0x42>" (no newline). */
void ksym_print(uint32_t eip);

int ksym_total(void);

#endif
