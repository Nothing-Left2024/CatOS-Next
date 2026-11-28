#ifndef RECOVERY_H
#define RECOVERY_H

#include <stdint.h>

/* Phase 5c: crash detection via a clean/dirty marker.
 *
 * A full write-ahead journal is out of scope for now.  This implements the
 * first and most important property: noticing that the volume was NOT
 * unmounted cleanly, so the user is told to run `fsck -r` instead of
 * silently trusting metadata that may have been half-updated.
 *
 * The marker lives in /var/log/state and is written on mount (dirty) and on
 * a clean shutdown/reboot (clean).  A hard power cut leaves "dirty" behind.
 */

#define RECOVERY_STATE_PATH "/var/log/state"

void recovery_mark_dirty(void);   /* call right after a volume is mounted */
void recovery_mark_clean(void);   /* call on shutdown / reboot */
/* 1 = the previous session did not shut down cleanly. */
int  recovery_was_dirty(void);

#endif
