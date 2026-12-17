#ifndef YIADOM_CONSOLE_H
#define YIADOM_CONSOLE_H

#include <stdint.h>

/* Row 0 is a status bar; the scrolling console uses rows 1 to 24. */
void console_clear(void);
void console_set_color(uint8_t color);
uint8_t console_get_color(void);
void console_putc(char c);
void console_write(const char *text);
void console_status(const char *text);

#endif
