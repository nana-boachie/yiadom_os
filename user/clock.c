/* clock: an analogue clock in a window of its own, with the date. */
#include "sys.h"

#define FACE 0x1B1F26u
#define BACK 0x0E1014u
#define TICKS 0x5C6370u
#define HOUR 0xE6E6E6u
#define MINUTE 0xB8C4D6u
#define SECOND 0xE5534Bu

static int width, height, center_x, center_y, radius;

/* sin of the angle of minute mark `i` (0 at 12 o'clock, clockwise), times 1024. */
static int sine(uint32_t i)
{
    static const int16_t quarter[] = { 0, 107, 213, 316, 416, 512, 602, 685, 761, 828, 887, 935, 974, 1002, 1018, 1024 };
    i %= 60;
    int half = (int)(i % 30), value = quarter[half <= 15 ? half : 30 - half];
    return i < 30 ? value : -value;
}

/* A point `length` (in 1/1024ths of the radius) along mark `i`. */
static void point(uint32_t i, int length, int *x, int *y)
{
    int r = radius * length / 1024;
    *x = center_x + sine(i) * r / 1024;
    *y = center_y - sine(i + 15) * r / 1024;
}

static void draw_hand(uint32_t at, int length, int thickness, uint32_t color)
{
    int x, y;
    point(at, length, &x, &y);
    for (int dx = -thickness; dx <= thickness; dx++) {
        for (int dy = -thickness; dy <= thickness; dy++)
            draw_line(center_x + dx, center_y + dy, x + dx, y + dy, color);
    }
}

static void draw_face(void)
{
    draw_fill(0, 0, width, height, BACK);
    /* the dial: a filled disc, one row at a time */
    int r = radius + 6;
    for (int dy = -r; dy <= r; dy++) {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r)
            dx++;
        draw_fill(center_x - dx, center_y + dy, 2 * dx + 1, 1, FACE);
    }
    for (uint32_t i = 0; i < 60; i++) {
        int x0, y0, x1, y1;
        point(i, i % 5 == 0 ? 880 : 960, &x0, &y0);
        point(i, 1010, &x1, &y1);
        draw_line(x0, y0, x1, y1, i % 5 == 0 ? HOUR : TICKS);
    }
}

/* The hands, or with `erase` the same shapes in the colour of the face. */
static void draw_hands(const struct date *now, int erase)
{
    draw_hand(now->hour % 12 * 5 + now->minute / 12, 520, 2, erase ? FACE : HOUR);
    draw_hand(now->minute, 780, 1, erase ? FACE : MINUTE);
    draw_hand(now->second, 860, 0, erase ? FACE : SECOND);
    draw_fill(center_x - 3, center_y - 3, 7, 7, erase ? FACE : SECOND);
}

static void draw_caption(const struct date *now)
{
    static const char *const days[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char *const months[] = {
        "January", "February", "March", "April", "May", "June", "July", "August", "September",
        "October", "November", "December",
    };
    char date[40] = "", number[12], time[9] = "00:00:00";
    int y = center_y + radius + 18;
    if (y + 36 > height)
        return;
    append(date, sizeof date, days[now->weekday % 7]);
    append(date, sizeof date, " ");
    append(date, sizeof date, num_text((int)now->day, number));
    append(date, sizeof date, " ");
    append(date, sizeof date, months[(now->month + 11) % 12]);
    append(date, sizeof date, " ");
    append(date, sizeof date, num_text((int)now->year, number));
    uint32_t parts[3] = { now->hour, now->minute, now->second };
    for (int i = 0; i < 3; i++) {
        time[i * 3] = (char)('0' + parts[i] / 10);
        time[i * 3 + 1] = (char)('0' + parts[i] % 10);
    }
    draw_fill(0, y, width, 36, BACK);
    draw_text((width - (int)strlen(date) * 8) / 2, y, date, MINUTE, BACK);
    draw_text((width - 64) / 2, y + 18, time, HOUR, BACK);
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct date now, shown = { 0, 0, 0, 0, 0, 0, 0 };
    struct event e;
    int drawn = 0; /* the hands are on the face, at `shown` */
    if (!window_open()) {
        eprint("clock: needs the desktop and a free tile\n");
        return 1;
    }
    for (;;) {
        get_date(&now);
        if (radius && (!drawn || shown.second != now.second || shown.minute != now.minute)) {
            if (drawn)
                draw_hands(&shown, 1);
            draw_hands(&now, 0);
            draw_caption(&now);
            shown = now;
            drawn = 1;
        }
        if (!window_event(&e, 200))
            continue;
        if (e.kind == EVENT_CLOSE || (e.kind == EVENT_KEY && (e.key == 3 || e.key == 'q')))
            break;
        if (e.kind == EVENT_REDRAW) {
            width = e.x;
            height = e.y;
            int size = width < height - 60 ? width : height - 60;
            center_x = width / 2;
            center_y = (height - 44) / 2;
            radius = size / 2 - 16 > 20 ? size / 2 - 16 : 20;
            draw_face();
            drawn = 0;
        }
    }
    window_close();
    return 0;
}
