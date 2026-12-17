#ifndef YIADOM_DESKTOP_H
#define YIADOM_DESKTOP_H

#include <stdint.h>

/* The desktop: terminals tiled side by side on a 1024 x 768 screen, the
   first one on the left and the rest stacked on the right, with a status
   bar on top. Alt+Enter opens a terminal, Alt+Q closes one, Alt+Tab,
   Alt+arrows, Alt+1..8 or a click move the focus, Alt+M makes the focused
   terminal the main one and Alt+F shows it full screen. */
int desktop_start(void);              /* graphics mode and the first terminal; 0 = no graphics */
__attribute__((noreturn)) void desktop_run(void); /* draws and handles keys, forever */
int desktop_active(void);
void desktop_hotkey(int key);         /* from the keyboard interrupt, Alt held */
struct terminal;
/* Turns screen pixels into a cell of t (may fall outside it); 0 if t is hidden. */
int desktop_cell_at(const struct terminal *t, int32_t *x, int32_t *y);
void desktop_panic(void);             /* draws everything now: the system is halting */

#endif
