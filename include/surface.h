#ifndef SURFACE_H
#define SURFACE_H
#include <stdint.h>

int  surf_init(uint32_t want_bytes);
void *surf_alloc(uint32_t bytes);
void surf_reset(void);
uint32_t surf_total(void);
uint32_t surf_used(void);

#endif
