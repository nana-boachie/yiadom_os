/* cal [month year]: a calendar for this month, or the one you name. */
#include "sys.h"

static const char *const months[] = {
    "January", "February", "March", "April", "May", "June", "July", "August", "September",
    "October", "November", "December",
};

static int days_in(int month, int year)
{
    static const uint8_t days[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    return days[month - 1] + (month == 2 && leap);
}

/* The weekday of the first, 0 = Sunday, by Sakamoto's method. */
static int first_weekday(int month, int year)
{
    static const uint8_t t[] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 3)
        year--;
    return (year + year / 4 - year / 100 + year / 400 + t[month - 1] + 1) % 7;
}

int main(int argc, char **argv)
{
    struct date now;
    get_date(&now);
    int month = (int)now.month, year = (int)now.year;
    int ok = argc == 1 || (argc == 3 && parse_int(argv[1], &month) && parse_int(argv[2], &year));
    if (!ok || month < 1 || month > 12 || year < 1 || year > 9999) {
        eprint("usage: cal [month year], e.g. cal 3 2027\n");
        return 2;
    }
    int this_month = month == (int)now.month && year == (int)now.year;
    int first = first_weekday(month, year), days = days_in(month, year);

    int title = (int)strlen(months[month - 1]) + 5;
    print_left("", (size_t)(20 - title) / 2);
    print(months[month - 1]);
    print(" ");
    print_num(year);
    print("\nSu Mo Tu We Th Fr Sa\n");
    print_left("", (size_t)first * 3);
    for (int day = 1; day <= days; day++) {
        int today = this_month && day == (int)now.day;
        if (today)
            set_color(0x70); /* dark on light: today */
        print_num_right(day, 2);
        if (today)
            set_color(0x07);
        print((first + day) % 7 == 0 ? "\n" : " ");
    }
    if ((first + days) % 7 != 0)
        print("\n");
    return 0;
}
