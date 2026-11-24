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

#endif
