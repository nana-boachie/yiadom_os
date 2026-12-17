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

/* Column of the cursor on the current row, for redrawing an input line. */
unsigned console_column(void);
void console_set_column(unsigned column);

/* While a capture function is set, console output from the task that set
   it goes to the function instead of the screen; other tasks still print.
   The shell uses this for "command > file". */
typedef void (*console_capture_fn)(char c, void *context);
void console_capture(console_capture_fn function, void *context);
/* For foreground programs run by a captured built-in (sh script > file):
   captures `c` and returns 1 if a capture is on, else returns 0. */
int console_capture_putc(char c);
int console_capturing(void);
/* The current capture, to put it back after a nested one. */
void console_capture_get(console_capture_fn *function, void **context);

/* Draws text on the current row starting at `start`, then puts the cursor
   at `cursor`. Screen only: no serial mirror, no wrapping, no scrolling.
   The shell's line editor redraws its input with this. */
void console_draw(unsigned start, const char *text, unsigned cursor);

/* Counts characters written through the normal output path, so the line
   editor can notice when another task printed over its input line. */
uint32_t console_output_count(void);

/* Full-screen programs such as vi: write text at a screen position (no
   wrapping, no serial mirror) and place the cursor. Rows 1-24 are theirs;
   row 0 stays the status bar. Call console_clear() when finished. */
void console_put(unsigned row, unsigned column, const char *text, uint8_t attribute);
void console_place_cursor(unsigned row, unsigned column);

#endif
