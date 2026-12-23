#ifndef ELF64_H
#define ELF64_H

/* Load a static x86-64 ELF64 ET_EXEC from the FAT32 volume into the identity-
 * mapped low region, build an x86-64 SysV initial stack, and execute it via
 * the 64-bit ring-3 syscall bridge.  Returns 0 on success (program exited),
 * negative on error. */
int elf64_run(const char *path);

#endif
