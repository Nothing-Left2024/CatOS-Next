#ifndef MOUSE_H
#define MOUSE_H

#include <stdint.h>

/*
 * PS/2 mouse driver for CatOS CDE.  IRQ12 drains the 8042 into the packet
 * assembler as soon as data arrives, so the pointer keeps up even while the
 * CDE is busy repainting; mouse_poll() is the fallback used when interrupts
 * are off (system calls, mode switches).
 *
 * Buttons bit mask (returned by mouse_buttons()):
 *   bit 0 = left, bit 1 = right, bit 2 = middle.
 */

#define MOUSE_LEFT    0x01
#define MOUSE_RIGHT   0x02
#define MOUSE_MIDDLE  0x04

void mouse_init(void);
void mouse_poll(void);          /* drain the 8042, decode one packet at a time */
void mouse_irq(void);           /* IRQ12: drain everything the 8042 has queued */

/* Feed one auxiliary byte read by another 8042 reader (the blocking
 * keyboard path in kb_getkey()).  Keeps a single packet decoder. */
void mouse_push_byte(uint8_t b);

/* Movement scaling: num/den applied to every PS/2 count, fractions are
 * carried in a residue so slow motion is not lost.  Default 1/1. */
void mouse_set_speed(int num, int den);

/* Scroll wheel: accumulated signed notches since the last call.  Positive
 * means the wheel was rolled up.  The call clears the accumulator.
 * IntelliMouse detection happens in mouse_init(); on a plain 3-button mouse
 * this always returns 0. */
int  mouse_wheel(void);

int mouse_x(void);              /* absolute clamped position, screen coords */
int mouse_y(void);
int mouse_buttons(void);        /* current held button mask */
int mouse_dx(void);             /* signed movement since last mouse_poll */
int mouse_dy(void);
int mouse_left_just_pressed(void);   /* edge: left went down since poll */

#endif
