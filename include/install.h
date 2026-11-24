#ifndef INSTALL_H
#define INSTALL_H

/* Graphical installer (mode 13h).  Called by the shell's `install`
 * command; returns 0 when a disk was installed, 1 when the user cancelled,
 * -1 when the panel could not come up (no framebuffer). */
int install_run(void);

#endif
