#ifndef KLOG_H
#define KLOG_H

#include <stdint.h>

/* Phase 5: persistent kernel log ("dmesg").
 *
 * An in-memory ring of timestamped lines, mirrored to /var/log/klog on
 * shutdown/reboot/panic.  At the next boot the previous file is loaded so
 * `dmesg -p` can show what the machine did (and how it died) last time.
 */

#define KLOG_MAX_LINES 192
#define KLOG_TAG_MAX   10
#define KLOG_MSG_MAX   88
#define KLOG_PREV_MAX  4096

void     klog_init(void);
/* Append one line.  Safe from early boot: ticks() simply reads 0 before the
 * PIT is running. */
void     klog_add(const char *tag, const char *msg);

/* Print the current boot's log (include_prev=0) or the previous boot's
 * saved log (include_prev=1) to VGA.  Returns the number of lines shown. */
int      klog_dump(int include_prev);

/* Load /var/log/klog into the previous-boot buffer (call after fs mount). */
void     klog_load_prev(void);
int      klog_has_prev(void);

/* Write "current boot + previous boot" to /var/log/klog.  0 = ok. */
int      klog_save(void);

/* Number of lines currently in the ring (diagnostics). */
int      klog_count(void);

#endif
