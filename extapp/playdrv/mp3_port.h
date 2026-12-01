#ifndef MP3_PORT_H
#define MP3_PORT_H

/* Port layer for keyj's minimp3 inside a CatOS CE program.
 * All libc helpers route to the CE API supplied by the kernel. */

#include <stdint.h>
#include <stddef.h>

/* Provided by playdrv_ce.c using CE_API()->alloc/free. */
extern void *ce_malloc(int size);
extern void *ce_calloc(int size, int nmemb);
extern void *ce_realloc(void *p, int size);
extern void  ce_free(void *p);
extern void *ce_memset(void *d, int c, int n);
extern void *ce_memcpy(void *d, const void *s, int n);
extern void *ce_memmove(void *d, const void *s, int n);

#define INLINE
#define libc_malloc   ce_malloc
#define libc_calloc   ce_calloc
#define libc_realloc  ce_realloc
#define libc_free     ce_free
#define libc_memset   ce_memset
#define libc_memcpy   ce_memcpy
#define libc_memmove  ce_memmove
#define memcpy(d, s, n) ce_memcpy((d), (s), (n))

#endif
