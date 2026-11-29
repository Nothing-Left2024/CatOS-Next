#ifndef BOOTSPLASH_H
#define BOOTSPLASH_H

/* Boot splash: a text-mode startup screen with a progress bar.
 *
 * The kernel boots in VGA text mode, so the splash is drawn with the CP437
 * block glyphs rather than pixels: no mode switch means the shell that
 * follows starts from a clean text console.  Each init step reports a
 * percentage and a short label.
 */

void bootsplash_init(void);                     /* paint the frame at 0% */
void bootsplash_step(int pct, const char *what);/* advance the bar */
void bootsplash_done(void);                     /* clear and leave quietly */

#endif
