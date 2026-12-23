#ifndef LM64_H
#define LM64_H

/* Run a 64-bit ring-3 user program that issues syscall write(1, "LM64_USER_OK\n")
 * and syscall exit(0), then return to the 32-bit kernel.
 * Emits "LM64_USER_OK\n" to COM1 on success.  Returns 0 on success, -1 if
 * long mode is not supported. */
int lm64_selftest(void);

/* Build the 4-level PML4 identity map for the low 1 GiB and return its
 * physical base.  Shared by lm64_selftest() and the ELF64 loader. */
uint32_t lm64_setup_paging(void);

/* Enter IA-32e / ring-3 at user_entry with user_rsp and run until exit(). */
int lm64_run(uint32_t pml4_phys, uint32_t user_entry, uint32_t user_rsp);

#endif
