#ifndef RTC_H
#define RTC_H

#include <stdint.h>

typedef struct {
    int year, month, day, hour, minute, second;
} rtc_time_t;

void rtc_read(rtc_time_t *t);

/* Unix epoch seconds (UTC) from the CMOS clock, valid 2000-2100.  Used by
 * the Linux gettimeofday/time syscalls and TLS certificate checks. */
unsigned int rtc_epoch(void);

#endif
