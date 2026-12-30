#ifndef YIADOM_DESKTOP_H
#define YIADOM_DESKTOP_H

#include <stdint.h>

/* The desktop: terminals tiled side by side on a 1024 x 768 screen, the
   first one on the left and the rest stacked on the right, with a status
   bar on top. Alt+Enter opens a terminal, Alt+Q closes one, Alt+Tab,
   Alt+arrows, Alt+1..8 or a click move the focus, Alt+M makes the focused
   terminal the main one and Alt+F shows it full screen. Each tile has a
   title bar with full-screen and close buttons, and the Menu button (Alt+A)
   opens programs. Dragging over a terminal copies text. */
int desktop_start(void);              /* graphics mode and the first terminal; 0 = no graphics */
__attribute__((noreturn)) void desktop_run(void); /* draws and handles keys, forever */
int desktop_active(void);
void desktop_hotkey(int key);         /* from the keyboard interrupt, Alt held */
int desktop_takes_keys(void);         /* the menu or key list is open: it gets every key */
struct terminal;
/* Turns screen pixels into a cell of t (may fall outside it); 0 if t is hidden. */
int desktop_cell_at(const struct terminal *t, int32_t *x, int32_t *y);
void desktop_panic(void);             /* draws everything now: the system is halting */

/* Program windows: a tile a program draws in, with a queue of events. */
enum { DRAW_FILL = 1, DRAW_LINE, DRAW_TEXT };
struct window_draw {
    uint32_t op;
    int32_t x, y, w, h;      /* a rectangle; a line goes from (x, y) to (w, h) */
    uint32_t color, background; /* 0xRRGGBB */
    const char *text;
    uint32_t length;
};
/* The clipboard, shared by the terminals and programs. Setting it copies
   the text; getting it copies at most `size` bytes and returns how many. */
int desktop_clipboard_set(const char *text, uint32_t length); /* 0 if out of memory */
uint32_t desktop_clipboard_get(char *out, uint32_t size);
struct window_event;
struct task;
struct terminal *desktop_window_open(struct task *owner); /* 0: no desktop, or no room */
int desktop_request_terminal(const char *command); /* a new terminal that runs `command` */
void desktop_window_draw(struct terminal *w, const struct window_draw *draw, uint32_t count);
/* The next event, waiting up to timeout_ms (0xFFFFFFFF: forever); 0 if none came. */
int desktop_window_wait(struct terminal *w, struct window_event *event, uint32_t timeout_ms);
void desktop_window_closed(struct terminal *w); /* by the program, or it ended */

#endif
