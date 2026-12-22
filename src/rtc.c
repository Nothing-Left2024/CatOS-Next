#include "rtc.h"
#include "io.h"

/* CMOS RTC ports */
#define RTC_ADDR 0x70
#define RTC_DATA 0x71

static uint8_t cmos_read(uint8_t reg) {
    outb(RTC_ADDR, reg);
    return inb(RTC_DATA);
}

static int update_in_progress(void) {
    outb(RTC_ADDR, 0x0A);
    return inb(RTC_DATA) & 0x80;
}

static uint8_t bcd2bin(uint8_t v) { return (v & 0x0F) + ((v >> 4) * 10); }

void rtc_read(rtc_time_t *t) {
    while (update_in_progress()) {}
    uint8_t ss = cmos_read(0x00);
    uint8_t mm = cmos_read(0x02);
    uint8_t hh = cmos_read(0x04);
    uint8_t dy = cmos_read(0x07);
    uint8_t mo = cmos_read(0x08);
    uint8_t yr = cmos_read(0x09);
    uint8_t st = cmos_read(0x0B);

    /* If bit 2 of register B is 0, values are BCD */
    if (!(st & 0x04)) {
        ss = bcd2bin(ss); mm = bcd2bin(mm); hh = bcd2bin(hh);
        dy = bcd2bin(dy); mo = bcd2bin(mo); yr = bcd2bin(yr);
    }
    /* 24-hour mode if bit 1 of B set; otherwise convert */
    if (!(st & 0x02)) {
        /* 12-hour format: convert */
        uint8_t pm = hh & 0x80;
        hh &= 0x7F;
        if (pm) { if (hh != 12) hh += 12; } else { if (hh == 12) hh = 0; }
    }
    t->second = ss; t->minute = mm; t->hour = hh;
    t->day = dy; t->month = mo; t->year = 2000 + yr;
}

/* Days from civil date to 1970-01-01 (Howard Hinnant's algorithm, adjusted
 * for a day count starting at 1970).  Works for any positive Gregorian year. */
static long days_from_civil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

unsigned int rtc_epoch(void) {
    rtc_time_t t;
    rtc_read(&t);
    long days = days_from_civil(t.year, (unsigned)t.month, (unsigned)t.day);
    long secs = days * 86400L + (long)t.hour * 3600L +
                (long)t.minute * 60L + (long)t.second;
    if (secs < 0) secs = 0;
    return (unsigned int)secs;
}
