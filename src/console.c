#include "console.h"
#include "desktop.h"
#include "heap.h"
#include "io.h"
#include "kstring.h"
#include "serial.h"
#include "timer.h"
#include <stddef.h>

enum { STATUS_COLOR = 0x1F, VGA_WIDTH = 80, VGA_HEIGHT = 25 };
static struct terminal text_terminal = {
    .cells = (uint16_t *)0xB8000, .columns = VGA_WIDTH, .rows = VGA_HEIGHT, .top = 1, .row = 1,
    .color = 0x07, .hardware_cursor = 1, .capture_from = 0xFFFFFFFF, .drawn_cursor = -1,
};
static struct terminal *focused = &text_terminal;
static struct terminal *last_text; /* the focused terminal, when a window has the focus */
static uint16_t *status_cells = (uint16_t *)0xB8000; /* VGA row 0 until the desktop starts */
static unsigned status_width = VGA_WIDTH;

static uint16_t cell(char character, uint8_t attribute)
{
    return (uint16_t)(uint8_t)character | ((uint16_t)attribute << 8);
}

static void blank(uint16_t *cells, unsigned count, uint8_t color)
{
    for (unsigned i = 0; i < count; ++i)
        cells[i] = cell(' ', color);
}

static void update_cursor(struct terminal *t)
{
    if (!t->hardware_cursor)
        return; /* the desktop draws its own */
    uint16_t position = (uint16_t)(t->row * t->columns + t->column);
    outb(0x3D4, 0x0F);
    outb(0x3D5, (uint8_t)(position & 0xFF));
    outb(0x3D4, 0x0E);
    outb(0x3D5, (uint8_t)(position >> 8));
}

struct terminal *console_text_terminal(void)
{
    return &text_terminal;
}

struct terminal *console_new_terminal(unsigned columns, unsigned rows)
{
    struct terminal *t = kzalloc(sizeof *t);
    if (!t)
        return 0;
    t->color = 0x07;
    t->capture_from = 0xFFFFFFFF;
    t->drawn_cursor = -1;
    if (!console_resize(t, columns, rows)) {
        kfree(t);
        return 0;
    }
    return t;
}

void console_free_terminal(struct terminal *t)
{
    if (focused == t)
        focused = 0;
    if (last_text == t)
        last_text = 0;
    kfree(t->cells);
    kfree(t->shown);
    kfree(t);
}

int console_resize(struct terminal *t, unsigned columns, unsigned rows)
{
    if (columns > MAX_COLUMNS)
        columns = MAX_COLUMNS;
    uint16_t *cells = kmalloc(columns * rows * sizeof *cells);
    uint16_t *shown = kmalloc(columns * rows * sizeof *shown);
    if (!cells || !shown) {
        kfree(cells);
        kfree(shown);
        return 0;
    }
    blank(cells, columns * rows, t->color);
    memset(shown, 0xFF, columns * rows * sizeof *shown); /* nothing drawn yet */

    uint32_t flags = irq_save();
    /* Keep the rows that end at the cursor, so the prompt stays in view. */
    unsigned drop = 0, cursor_row = t->cells ? t->row : t->top;
    if (cursor_row >= rows)
        drop = cursor_row + 1 - rows;
    for (unsigned r = 0; t->cells && r + drop < t->rows && r < rows; ++r)
        for (unsigned c = 0; c < t->columns && c < columns; ++c)
            cells[r * columns + c] = t->cells[(r + drop) * t->columns + c];
    uint16_t *old_cells = t->cells, *old_shown = t->shown;
    t->hardware_cursor = 0;
    t->cells = cells;
    t->shown = shown;
    t->columns = columns;
    t->rows = rows;
    t->row = cursor_row - drop;
    if (t->column >= columns)
        t->column = columns - 1;
    t->drawn_cursor = -1;
    t->scrolled = 0;
    t->repaint = 1;
    irq_restore(flags);
    if (old_cells != text_terminal.cells)
        kfree(old_cells);
    kfree(old_shown);
    return 1;
}

struct terminal *console_terminal_of(const struct task *task)
{
    if (task && task->term)
        return task->term;
    if (focused && !focused->is_window)
        return focused;
    return last_text ? last_text : &text_terminal; /* no terminal open: nowhere visible */
}

struct terminal *console_terminal(void)
{
    return console_terminal_of(task_current());
}

struct terminal *console_focused(void)
{
    return focused;
}

void console_focus(struct terminal *t)
{
    focused = t;
    if (t && !t->is_window)
        last_text = t;
}

void *console_shell(void)
{
    return console_terminal()->shell;
}

void console_set_shell(void *state)
{
    struct terminal *t = console_terminal();
    t->shell = state;
    if (state)
        t->shell_task = task_current();
}

char *console_take_start_command(void)
{
    struct terminal *t = console_terminal();
    char *command = t->start_command;
    t->start_command = 0;
    return command;
}

void console_close_own(void)
{
    console_terminal()->closing = 1;
}

int console_closing(void)
{
    struct terminal *t = console_terminal();
    return t && t->closing;
}

void console_set_color(uint8_t new_color)
{
    console_terminal()->color = new_color;
}

uint8_t console_get_color(void)
{
    return console_terminal()->color;
}

void console_clear(void)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    blank(t->cells + t->top * t->columns, (t->rows - t->top) * t->columns, t->color);
    t->row = t->top;
    t->column = 0;
    update_cursor(t);
    irq_restore(flags);
}

static void next_line(struct terminal *t)
{
    t->column = 0;
    if (++t->row < t->rows)
        return;
    uint16_t *first = t->cells + t->top * t->columns;
    memmove(first, first + t->columns, (t->rows - 1 - t->top) * t->columns * sizeof *first);
    t->row = t->rows - 1;
    blank(t->cells + t->row * t->columns, t->columns, t->color);
    ++t->scrolled;
}

static void put(struct terminal *t, char c)
{
    ++t->output_count;
    serial_putc(c);
    if (c == '\n') {
        next_line(t);
    } else if (c == '\r') {
        t->column = 0;
    } else if (c == '\b') {
        if (t->column > 0)
            t->cells[t->row * t->columns + --t->column] = cell(' ', t->color);
    } else if (c == '\t') {
        do
            put(t, ' ');
        while (t->column % 4);
    } else {
        t->cells[t->row * t->columns + t->column] = cell(c, t->color);
        if (++t->column == t->columns)
            next_line(t);
    }
}

void console_write_to(struct terminal *t, const char *text)
{
    if (!t || t->is_window) /* a program's window has no text */
        return;
    uint32_t flags = irq_save();
    while (*text)
        put(t, *text++);
    update_cursor(t);
    irq_restore(flags);
}

void console_putc(char c)
{
    struct terminal *t = console_terminal();
    if (t->capture && task_current() == t->capture_owner) {
        t->capture(c, t->capture_context);
        return;
    }
    uint32_t flags = irq_save();
    put(t, c);
    update_cursor(t);
    irq_restore(flags);
}

void console_write(const char *text)
{
    struct terminal *t = console_terminal();
    if (t->capture && task_current() == t->capture_owner) {
        while (*text)
            t->capture(*text++, t->capture_context);
        return;
    }
    console_write_to(t, text);
}

void console_status(const char *text)
{
    uint32_t flags = irq_save();
    unsigned i = 0;
    for (; text[i] && i < status_width; ++i)
        status_cells[i] = cell(text[i], STATUS_COLOR);
    for (; i < status_width; ++i)
        status_cells[i] = cell(' ', STATUS_COLOR);
    irq_restore(flags);
}

void console_status_to(uint16_t *cells, unsigned width)
{
    status_cells = cells;
    status_width = width;
}

void console_size(unsigned *columns, unsigned *rows)
{
    struct terminal *t = console_terminal();
    *columns = t->columns;
    *rows = t->rows - t->top;
}

unsigned console_column(void)
{
    return console_terminal()->column;
}

void console_set_column(unsigned new_column)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    t->column = new_column < t->columns ? new_column : t->columns - 1;
    update_cursor(t);
    irq_restore(flags);
}

void console_capture_get(console_capture_fn *function, void **context)
{
    struct terminal *t = console_terminal();
    *function = t->capture;
    *context = t->capture_context;
}

int console_capturing(void)
{
    return console_terminal()->capture != 0;
}

int console_capture_putc(char c)
{
    struct terminal *t = console_terminal();
    console_capture_fn function = t->capture;
    if (!function)
        return 0;
    function(c, t->capture_context);
    return 1;
}

void console_capture(console_capture_fn function, void *context)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    t->capture = function;
    t->capture_context = context;
    t->capture_owner = task_current();
    irq_restore(flags);
}

void console_draw(unsigned start, const char *text, unsigned cursor)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    for (unsigned at = start; *text && at < t->columns; ++at)
        t->cells[t->row * t->columns + at] = cell(*text++, t->color);
    t->column = cursor < t->columns ? cursor : t->columns - 1;
    update_cursor(t);
    irq_restore(flags);
}

void console_draw_color(unsigned start, const char *text, uint8_t attribute)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    for (unsigned at = start; *text && at < t->columns; ++at)
        t->cells[t->row * t->columns + at] = cell(*text++, attribute);
    irq_restore(flags);
}

uint32_t console_output_count(void)
{
    return console_terminal()->output_count;
}

void console_put(unsigned at_row, unsigned at_column, const char *text, uint8_t attribute)
{
    struct terminal *t = console_terminal();
    at_row += t->top;
    if (at_row >= t->rows)
        return;
    uint32_t flags = irq_save();
    for (unsigned c = at_column; *text && c < t->columns; ++c)
        t->cells[at_row * t->columns + c] = cell(*text++, attribute);
    irq_restore(flags);
}

void console_put_cells(unsigned at_row, unsigned at_column, const uint16_t *cells, unsigned count)
{
    struct terminal *t = console_terminal();
    at_row += t->top;
    if (at_row >= t->rows || at_column >= t->columns)
        return;
    if (count > t->columns - at_column)
        count = t->columns - at_column;
    uint32_t flags = irq_save();
    memcpy(t->cells + at_row * t->columns + at_column, cells, count * sizeof *cells);
    irq_restore(flags);
}

void console_place_cursor(unsigned at_row, unsigned at_column)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    at_row += t->top;
    t->row = at_row < t->rows ? at_row : t->rows - 1;
    t->column = at_column < t->columns ? at_column : t->columns - 1;
    update_cursor(t);
    irq_restore(flags);
}

int console_cell_at(int32_t x, int32_t y, unsigned *at_row, unsigned *at_column)
{
    struct terminal *t = console_terminal();
    t->mouse_tick = timer_ticks(); /* the desktop leaves its clicks alone */
    if (!desktop_active()) {  /* text mode: 8 x 16 pixel cells from the top left */
        x /= 8;
        y = y / 16 - (int32_t)t->top;
    } else if (!desktop_cell_at(t, &x, &y)) {
        return 0;
    }
    if (x < 0 || y < 0 || x >= (int32_t)t->columns || y >= (int32_t)(t->rows - t->top))
        return 0;
    *at_row = (unsigned)y;
    *at_column = (unsigned)x;
    return 1;
}
