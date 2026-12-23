#ifndef LM64_H
#define LM64_H

/* Run a 64-bit ring-3 user program that issues syscall write(1, "LM64_USER_OK\n")
 * and syscall exit(0), then return to the 32-bit kernel.
 * Emits "LM64_USER_OK\n" to COM1 on success.  Returns 0 on success, -1 if
 * long mode is not supported. */
int lm64_selftest(void);

#endif
