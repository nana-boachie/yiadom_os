#include "console.h"
#include <stddef.h>

enum { WIDTH = 80, HEIGHT = 25 };
static volatile uint16_t *const screen = (volatile uint16_t *)0xB8000;
static size_t row;
static size_t column;
static uint8_t color = 0x07;

static uint16_t cell(char character)
{
    return (uint16_t)(uint8_t)character | ((uint16_t)color << 8);
}

void console_set_color(uint8_t new_color)
{
    color = new_color;
}

void console_clear(void)
{
    for (size_t i = 0; i < WIDTH * HEIGHT; ++i)
        screen[i] = cell(' ');
    row = 0;
    column = 0;
}

static void next_line(void)
{
    column = 0;
    if (++row < HEIGHT)
        return;

    /* Copy upward: each source cell is read before it can be overwritten. */
    for (size_t i = 0; i < WIDTH * (HEIGHT - 1); ++i)
        screen[i] = screen[i + WIDTH];
    row = HEIGHT - 1;
    for (size_t i = 0; i < WIDTH; ++i)
        screen[row * WIDTH + i] = cell(' ');
}

void console_write(const char *text)
{
    for (size_t i = 0; text[i]; ++i) {
        if (text[i] == '\n') {
            next_line();
        } else if (text[i] == '\r') {
            column = 0;
        } else {
            screen[row * WIDTH + column] = cell(text[i]);
            if (++column == WIDTH)
                next_line();
        }
    }
}
