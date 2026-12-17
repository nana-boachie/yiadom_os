#ifndef YIADOM_RTC_H
#define YIADOM_RTC_H

#include <stdint.h>

/* The CMOS real-time clock. QEMU sets it to UTC by default. */
struct rtc_time {
    uint32_t year, month, day, hour, minute, second;
    uint32_t weekday; /* 0 = Sunday */
};

void rtc_read(struct rtc_time *time);
const char *rtc_weekday_name(uint32_t weekday);

#endif
