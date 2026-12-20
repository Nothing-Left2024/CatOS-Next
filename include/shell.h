#ifndef SHELL_H
#define SHELL_H

void shell_run(void);

/* Execute exactly one command line.  `nested` = 1 when called from the GUI
 * terminal through sys_shell(): interactive / console-switching commands
 * are refused and child programs run through ce_exec_nested() (which saves
 * and restores the caller's CE image) instead of ce_run(). */
int  shell_exec_line(const char *line, int nested);

/* Power the machine off (ACPI S5; falls back to a halted CPU on boards
 * that do not implement it).  Never returns. */
void power_off(void);

/* Kernel-side read access to the shell environment (PATH, HOME, USER, ...).
 * Returns a kernel pointer valid until that variable is changed; CE apps
 * use the copying API env_get() instead. */
const char *shell_env_get(const char *name);

#endif
