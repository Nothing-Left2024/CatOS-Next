#ifndef SYSMODE_H
#define SYSMODE_H

#include <stdint.h>

/* Run mode: is this a full installed system, or a throw-away live CD?
 *
 * The CD path builds a RAM disk when no real drive answers, so nothing
 * survives a reboot.  Advanced features that only make sense with durable
 * storage (persistent accounts, journal replay, ...) are gated behind
 * SYSMODE_INSTALLED; in live mode they print a hint to install instead of
 * pretending to work.
 */

#define SYSMODE_LIVE      0
#define SYSMODE_INSTALLED 1

/* Early boot: default to LIVE until a volume can be inspected. */
void        sysmode_init(void);
/* After a volume is mounted: decide installed vs live. */
void        sysmode_probe(void);
int         sysmode_get(void);
const char *sysmode_name(void);        /* "installed" / "live-cd" */

/* 1 when the full feature set is available.  Otherwise prints the install
 * hint (at most once per feature name) and returns 0. */
int         sysmode_full(const char *feature);

/* One-line status for the boot banner. */
void        sysmode_banner(void);

#endif
