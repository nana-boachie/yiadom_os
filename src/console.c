#include "console.h"
#include "io.h"
#include "serial.h"
#include <stddef.h>

enum { WIDTH = 80, HEIGHT = 25, TOP = 1, STATUS_COLOR = 0x1F };
static volatile uint16_t *const screen = (volatile uint16_t *)0xB8000;
static size_t row = TOP;
static size_t column;
static uint8_t color = 0x07;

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
    uint32_t flags = irq_save();
    put(c);
    update_cursor();
    irq_restore(flags);
}

void console_write(const char *text)
{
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
