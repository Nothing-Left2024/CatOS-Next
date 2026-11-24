#ifndef SYSCALL_H
#define SYSCALL_H

#include <stdint.h>
#include "idt.h"

/* int 0x80 front end.  User code reaches the kernel through one 8-byte
 * trampoline per API entry (`mov eax,index; int 0x80; ret`) living in the
 * process' private stub page; the dispatcher forwards the six stack
 * arguments to the matching kernel function. */

frame_t *syscall_dispatch(frame_t *f);

/* C-callable thunk: calls fn with the six cdecl arguments in args[]. */
uint32_t sys_call6(void *fn, uint32_t *args);

#endif
