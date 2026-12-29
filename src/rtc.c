#include "rtc.h"
#include "io.h"

enum {
    CMOS_ADDRESS = 0x70, CMOS_DATA = 0x71,
    REG_SECOND = 0x00, REG_MINUTE = 0x02, REG_HOUR = 0x04, REG_DAY = 0x07,
    REG_MONTH = 0x08, REG_YEAR = 0x09, REG_STATUS_A = 0x0A, REG_STATUS_B = 0x0B,
    REG_CENTURY = 0x32,
};

static uint8_t cmos(uint8_t reg)
{
    /* Selecting a register and reading it must not be split by a task
       switch, or another reader could select a different register. */
    uint32_t flags = irq_save();
    outb(CMOS_ADDRESS, (uint8_t)(0x80 | reg)); /* bit 7 keeps NMIs disabled */
    uint8_t value = inb(CMOS_DATA);
    irq_restore(flags);
    return value;
}

static void read_raw(uint8_t r[7])
{
    while (cmos(REG_STATUS_A) & 0x80) { /* an update is in progress */
    }
    r[0] = cmos(REG_SECOND);
    r[1] = cmos(REG_MINUTE);
    r[2] = cmos(REG_HOUR);
    r[3] = cmos(REG_DAY);
    r[4] = cmos(REG_MONTH);
    r[5] = cmos(REG_YEAR);
    r[6] = cmos(REG_CENTURY);
}

static uint32_t from_bcd(uint8_t value)
{
    return (uint32_t)(value & 0x0F) + (uint32_t)(value >> 4) * 10;
}

/* Sakamoto's method; valid for Gregorian dates. */
static uint32_t weekday(uint32_t year, uint32_t month, uint32_t day)
{
    static const uint32_t offsets[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (month < 3)
        year -= 1;
    return (year + year / 4 - year / 100 + year / 400 + offsets[month - 1] + day) % 7;
}

void rtc_read(struct rtc_time *t)
{
    uint8_t a[7], b[7];
    /* Read until two consecutive reads agree, so no field changed midway. */
    read_raw(a);
    for (;;) {
        read_raw(b);
        int same = 1;
        for (int i = 0; i < 7; ++i)
            if (a[i] != b[i])
                same = 0;
        if (same)
            break;
        for (int i = 0; i < 7; ++i)
            a[i] = b[i];
    }

    uint8_t status = cmos(REG_STATUS_B);
    int binary = status & 0x04, hours24 = status & 0x02;
    int pm = a[2] & 0x80;
    a[2] &= 0x7F;

    uint32_t v[7];
    for (int i = 0; i < 7; ++i)
        v[i] = binary ? a[i] : from_bcd(a[i]);

    if (!hours24) {
        v[2] %= 12;
        if (pm)
            v[2] += 12;
    }
    t->second = v[0];
    t->minute = v[1];
    t->hour = v[2];
    t->day = v[3];
    t->month = v[4] >= 1 && v[4] <= 12 ? v[4] : 1;
    t->year = (v[6] >= 19 && v[6] <= 30 ? v[6] * 100 : 2000) + v[5];
    t->weekday = weekday(t->year, t->month, t->day);
}

const char *rtc_weekday_name(uint32_t day)
{
    static const char *const names[7] = {"Sunday", "Monday", "Tuesday", "Wednesday",
                                         "Thursday", "Friday", "Saturday"};
    return names[day % 7];
}
