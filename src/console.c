#include "console.h"
#include "task.h"
#include "io.h"
#include "serial.h"
#include <stddef.h>

enum { WIDTH = 80, HEIGHT = 25, TOP = 1, STATUS_COLOR = 0x1F };
static volatile uint16_t *const screen = (volatile uint16_t *)0xB8000;
static size_t row = TOP;
static size_t column;
static uint8_t color = 0x07;
static console_capture_fn capture;
static void *capture_context;
static struct task *capture_owner; /* other tasks keep printing to the screen */
static uint32_t output_count;

static uint16_t cell(char character, uint8_t attribute)
{
    return (uint16_t)(uint8_t)character | ((uint16_t)attribute << 8);
}

static void update_cursor(void)
{
    uint16_t position = (uint16_t)(row * WIDTH + column);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(position & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(position >> 8));
}

void console_set_color(uint8_t new_color)
{
    color = new_color;
}

uint8_t console_get_color(void)
{
    return color;
}

void console_clear(void)
{
    uint32_t flags = irq_save();
    for (size_t i = TOP * WIDTH; i < WIDTH * HEIGHT; ++i)
        screen[i] = cell(' ', color);
    row = TOP;
    column = 0;
    update_cursor();
    irq_restore(flags);
}

static void next_line(void)
{
    column = 0;
    if (++row < HEIGHT)
        return;
    for (size_t i = TOP * WIDTH; i < WIDTH * (HEIGHT - 1); ++i)
        screen[i] = screen[i + WIDTH];
    row = HEIGHT - 1;
    for (size_t i = 0; i < WIDTH; ++i)
        screen[row * WIDTH + i] = cell(' ', color);
}

static void put(char c)
{
    ++output_count;
    serial_putc(c);
    if (c == '\n') {
        next_line();
    } else if (c == '\r') {
        column = 0;
    } else if (c == '\b') {
        if (column > 0)
            screen[row * WIDTH + --column] = cell(' ', color);
    } else if (c == '\t') {
        do
            put(' ');
        while (column % 4);
    } else {
        screen[row * WIDTH + column] = cell(c, color);
        if (++column == WIDTH)
            next_line();
    }
}

void console_putc(char c)
{
    if (capture && task_current() == capture_owner) {
        capture(c, capture_context);
        return;
    }
    uint32_t flags = irq_save();
    put(c);
    update_cursor();
    irq_restore(flags);
}

void console_write(const char *text)
{
    if (capture && task_current() == capture_owner) {
        for (size_t i = 0; text[i]; ++i)
            capture(text[i], capture_context);
        return;
    }
    uint32_t flags = irq_save();
    for (size_t i = 0; text[i]; ++i)
        put(text[i]);
    update_cursor();
    irq_restore(flags);
}

void console_status(const char *text)
{
    uint32_t flags = irq_save();
    size_t i = 0;
    for (; text[i] && i < WIDTH; ++i)
        screen[i] = cell(text[i], STATUS_COLOR);
    for (; i < WIDTH; ++i)
        screen[i] = cell(' ', STATUS_COLOR);
    irq_restore(flags);
}

unsigned console_column(void)
{
    return (unsigned)column;
}

void console_set_column(unsigned new_column)
{
    uint32_t flags = irq_save();
    column = new_column < WIDTH ? new_column : WIDTH - 1;
    update_cursor();
    irq_restore(flags);
}

void console_capture_get(console_capture_fn *function, void **context)
{
    *function = capture;
    *context = capture_context;
}

int console_capturing(void)
{
    return capture != 0;
}

int console_capture_putc(char c)
{
    console_capture_fn function = capture;
    if (!function)
        return 0;
    function(c, capture_context);
    return 1;
}

void console_capture(console_capture_fn function, void *context)
{
    uint32_t flags = irq_save();
    capture = function;
    capture_context = context;
    capture_owner = task_current();
    irq_restore(flags);
}

void console_draw(unsigned start, const char *text, unsigned cursor)
{
    uint32_t flags = irq_save();
    for (size_t at = start; *text && at < WIDTH; ++at)
        screen[row * WIDTH + at] = cell(*text++, color);
    column = cursor < WIDTH ? cursor : WIDTH - 1;
    update_cursor();
    irq_restore(flags);
}

uint32_t console_output_count(void)
{
    return output_count;
}

void console_put(unsigned at_row, unsigned at_column, const char *text, uint8_t attribute)
{
    if (at_row < TOP || at_row >= HEIGHT)
        return;
    uint32_t flags = irq_save();
    for (unsigned c = at_column; *text && c < WIDTH; ++c)
        screen[at_row * WIDTH + c] = cell(*text++, attribute);
    irq_restore(flags);
}

void console_place_cursor(unsigned at_row, unsigned at_column)
{
    uint32_t flags = irq_save();
    row = at_row >= TOP && at_row < HEIGHT ? at_row : HEIGHT - 1;
    column = at_column < WIDTH ? at_column : WIDTH - 1;
    update_cursor();
    irq_restore(flags);
}
