#ifndef YIADOM_CONSOLE_H
#define YIADOM_CONSOLE_H

#include <stdint.h>

void console_clear(void);
void console_set_color(uint8_t color);
void console_write(const char *text);

#endif
