#ifndef YIADOM_CONSOLE_H
#define YIADOM_CONSOLE_H

#include "check.h"
#include "task.h"
#include <stddef.h>
#include <stdint.h>

/* A terminal: a grid of character cells with a cursor, its own keyboard
   queue and its own shell. Text mode has one, drawn straight into VGA
   memory; the desktop has several, painted into tiles by src/rust/desktop.rs.
   Every task writes to and reads from the terminal it was started in. */
typedef void (*console_capture_fn)(char c, void *context);
enum { MAX_COLUMNS = 128, TERMINAL_KEYS = 128, WINDOW_EVENTS = 32 };

/* A program's window is a tile too: the same struct, with no text cells. */
enum { EVENT_REDRAW = 1, EVENT_KEY, EVENT_MOUSE_DOWN, EVENT_MOUSE_UP, EVENT_MOUSE_MOVE, EVENT_CLOSE };
struct window_event {
    uint16_t type, key;  /* key: for EVENT_KEY */
    int16_t x, y;        /* mouse position in the window; size for EVENT_REDRAW */
    uint32_t buttons;
};

struct terminal {
    uint16_t *cells;              /* rows x columns of character | attribute << 8 */
    unsigned columns, rows, top;  /* the console uses rows top..rows-1 */
    unsigned row, column;         /* the cursor */
    uint8_t color, hardware_cursor, closing, number;
    uint32_t output_count;        /* characters written: the line editor's check */
    uint32_t scrolled;            /* lines scrolled since the desktop last drew it */
    console_capture_fn capture;   /* "command > file": output goes here instead */
    void *capture_context;
    struct task *capture_owner;
    uint8_t keys[TERMINAL_KEYS];  /* typed keys waiting to be read */
    volatile unsigned head, tail;
    struct task *waiter;          /* blocked in keyboard_getkey */
    uint32_t foreground;          /* process.c: the group that gets the keys */
    uint32_t interrupted;         /* the last group stopped with Ctrl+C */
    uint32_t capture_from;
    struct task *shell_task;
    void *shell;                  /* shell.c's state for this terminal */
    struct task_wait shell_ended;
    char *start_command;          /* run by a new shell before its first prompt */
    /* src/rust/desktop.rs */
    int32_t x, y, width, height;  /* the tile, in pixels */
    uint16_t *shown;              /* what is on the screen now */
    int drawn_cursor;             /* cell with the cursor drawn, -1 none */
    uint8_t repaint;
    /* program windows */
    uint8_t is_window, redraw, close_asked, close_sent;
    uint32_t close_deadline;      /* timer tick: stop the program if it is still open */
    struct task *owner;
    struct window_event events[WINDOW_EVENTS];
    volatile unsigned event_head, event_tail;
};
/* src/rust/console.rs has the same struct; these keep the two in step. */
/* If one of these stops the build, update src/rust/console.rs (struct
   terminal) or TaskFields in src/rust/c.rs (struct task) to match. */
STATIC_ASSERT(sizeof(struct terminal) == 652, terminal_size);
STATIC_ASSERT(offsetof(struct terminal, keys) == 48 && offsetof(struct terminal, shell_ended) == 208 &&
              offsetof(struct terminal, close_deadline) == 252 && offsetof(struct terminal, event_tail) == 648,
              terminal_layout);
STATIC_ASSERT(offsetof(struct task, term) == 56, task_layout);

/* The text-mode terminal (VGA memory, row 0 the status bar); it is the
   focused one until the desktop starts. */
struct terminal *console_text_terminal(void);
/* A desktop terminal of columns x rows. 0 if out of memory. */
struct terminal *console_new_terminal(unsigned columns, unsigned rows);
void console_free_terminal(struct terminal *t);
/* Gives t new dimensions, keeping the text around the cursor. 0 if out of memory. */
int console_resize(struct terminal *t, unsigned columns, unsigned rows);
struct terminal *console_terminal(void);                      /* the caller's */
struct terminal *console_terminal_of(const struct task *task);
struct terminal *console_focused(void);                       /* gets the keys */
void console_focus(struct terminal *t);
int console_closing(void);               /* the caller's terminal is being closed */
/* For the shell (src/rust/shell.rs): its state in the caller's terminal, the
   command a program asked a new terminal to run (taken once), and closing
   the terminal from `exit`. */
void *console_shell(void);
void console_set_shell(void *state);
char *console_take_start_command(void);
void console_close_own(void);
void console_write_to(struct terminal *t, const char *text);

void console_clear(void);
void console_set_color(uint8_t color);
uint8_t console_get_color(void);
void console_putc(char c);
void console_write(const char *text);
/* The status bar: row 0 in text mode, the top of the desktop. */
void console_status(const char *text);
/* The desktop keeps the status bar in memory instead of VGA row 0. */
void console_status_to(uint16_t *cells, unsigned width);
/* Columns and rows the caller's console has, below any status bar. */
void console_size(unsigned *columns, unsigned *rows);

/* Column of the cursor on the current row, for redrawing an input line. */
unsigned console_column(void);
void console_set_column(unsigned column);

/* While a capture function is set, console output from the task that set
   it goes to the function instead of the screen; other tasks still print.
   The shell uses this for "command > file". */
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
/* Draws text on the cursor's row from column start in one colour, leaving
   the cursor where it is. */
void console_draw_color(unsigned start, const char *text, uint8_t attribute);

/* Counts characters written through the normal output path, so the line
   editor can notice when another task printed over its input line. */
uint32_t console_output_count(void);

/* Full-screen programs such as vi: write text at a position in the
   caller's console (row 0 is its first row, below any status bar; no
   wrapping, no serial mirror) and place the cursor. Call console_clear()
   when finished. */
void console_put(unsigned row, unsigned column, const char *text, uint8_t attribute);
void console_place_cursor(unsigned row, unsigned column);
/* The same for a run of ready-made cells (character | attribute << 8). */
void console_put_cells(unsigned row, unsigned column, const uint16_t *cells, unsigned count);
/* The cell of the caller's console under a mouse position; 0 if outside. */
int console_cell_at(int32_t x, int32_t y, unsigned *row, unsigned *column);

#endif
