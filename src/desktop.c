#include "desktop.h"
#include "commands.h"
#include "console.h"
#include "gfx.h"
#include "io.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "mouse.h"
#include "process.h"
#include "shell.h"
#include "task.h"

enum {
    WIDTH = 1024, HEIGHT = 768, MAX_TERMINALS = 8,
    BAR = 16, GAP = 4, BORDER = 2, PAD = 3, INSET = BORDER + PAD,
    POINTER_W = 11, POINTER_H = 17, FRAME_MS = 20,
    BACKGROUND = 0x16191E, EDGE = 0x2A2F37, FOCUS_EDGE = 0x6FA8F5,
};

/* The 16 text colors (VGA attribute numbers), a little softer than VGA's. */
static const uint32_t palette[16] = {
    0x0C0E12, 0x2B4F81, 0x4E9A06, 0x06989A, 0xCC3333, 0x8E5BA8, 0xC4A000, 0xC8CCD0,
    0x5C6370, 0x6FA8F5, 0x8AE234, 0x34E2E2, 0xFF6B6B, 0xD49BE8, 0xFCE94F, 0xF5F7FA,
};

static const char *const pointer[POINTER_H] = {
    "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X",
    "X........X", "X.....XXXXX", "X..X..X", "X.X X..X", "XX  X..X", "X    X..X",
    "     X..X", "      XX",
};

static struct terminal *terms[MAX_TERMINALS];
static int count, focus, zoomed, active, relayout, pointer_drawn;
static int32_t pointer_x, pointer_y;
static uint32_t under[POINTER_W * POINTER_H], last_buttons;
static uint16_t bar[MAX_COLUMNS], bar_shown[MAX_COLUMNS];
static uint16_t status_text[MAX_COLUMNS]; /* the status task writes here */
static volatile uint8_t hotkeys[16];
static volatile unsigned hot_head, hot_tail;

int desktop_active(void)
{
    return active;
}

void desktop_hotkey(int key)
{
    unsigned next = (hot_head + 1) % sizeof hotkeys;
    if (key && next != hot_tail) {
        hotkeys[hot_head] = (uint8_t)key;
        hot_head = next;
    }
}

int desktop_cell_at(const struct terminal *t, int32_t *x, int32_t *y)
{
    if (!active || t->width <= 0)
        return 0;
    int32_t dx = *x - (t->x + INSET), dy = *y - (t->y + INSET);
    *x = dx < 0 ? -1 : dx / 8;
    *y = dy < 0 ? -1 : dy / 16;
    return 1;
}

/* ---- layout ------------------------------------------------------------- */

static void place(struct terminal *t, int32_t x, int32_t y, int32_t w, int32_t h)
{
    t->x = x;
    t->y = y;
    t->width = w;
    t->height = h;
    t->repaint = 1;
    if (w <= 0)
        return;
    unsigned columns = (unsigned)(w - 2 * INSET) / 8, rows = (unsigned)(h - 2 * INSET) / 16;
    if (columns != t->columns || rows != t->rows)
        console_resize(t, columns, rows);
}

/* The main terminal on the left, the others stacked on the right. */
static void layout(void)
{
    int32_t top = BAR + GAP, w = WIDTH - 2 * GAP, h = HEIGHT - top - GAP;
    gfx_fill(0, BAR, WIDTH, HEIGHT - BAR, BACKGROUND);
    for (int i = 0; i < count; ++i)
        place(terms[i], 0, 0, 0, 0);
    if (count == 0) {
        const char *hint = "No terminals open. Press Alt+Enter for one.";
        gfx_text((WIDTH - (int32_t)strlen(hint) * 8) / 2, HEIGHT / 2, hint, palette[8], BACKGROUND);
    } else if (count == 1 || zoomed) {
        place(terms[zoomed ? focus : 0], GAP, top, w, h);
    } else {
        int32_t main_w = (w - GAP) / 2, stack_x = GAP + main_w + GAP, stack_w = w - main_w - GAP;
        place(terms[0], GAP, top, main_w, h);
        int32_t n = count - 1, each = (h - (n - 1) * GAP) / n;
        for (int32_t i = 0; i < n; ++i) {
            int32_t y = top + i * (each + GAP);
            place(terms[i + 1], stack_x, y, stack_w, i == n - 1 ? top + h - y : each);
        }
    }
    relayout = 0;
}

/* ---- drawing ------------------------------------------------------------ */

static void draw_cell(int32_t x, int32_t y, uint16_t cell)
{
    uint8_t attribute = (uint8_t)(cell >> 8);
    gfx_glyph(x, y, (uint8_t)cell, palette[attribute & 15], palette[attribute >> 4 & 15]);
}

static void draw_terminal(struct terminal *t, int focused)
{
    if (t->width <= 0)
        return;
    int32_t ox = t->x + INSET, oy = t->y + INSET;
    unsigned columns = t->columns, rows = t->rows, cells = columns * rows;
    if (t->repaint) {
        gfx_fill(t->x + BORDER, t->y + BORDER, t->width - 2 * BORDER, t->height - 2 * BORDER, palette[0]);
        memset(t->shown, 0xFF, cells * sizeof *t->shown);
        t->drawn_cursor = -1;
        t->scrolled = 0;
        t->repaint = 0;
    }
    gfx_frame(t->x, t->y, t->width, t->height, BORDER, focused ? FOCUS_EDGE : EDGE);

    /* Text that scrolled moves on the screen too: no need to redraw it. */
    uint32_t flags = irq_save();
    unsigned lines = t->scrolled;
    t->scrolled = 0;
    irq_restore(flags);
    if (lines >= rows) {
        memset(t->shown, 0xFF, cells * sizeof *t->shown);
        t->drawn_cursor = -1;
    } else if (lines) {
        gfx_scroll_up(ox, oy, (int32_t)columns * 8, (int32_t)rows * 16, (int32_t)lines * 16);
        memmove(t->shown, t->shown + lines * columns, (rows - lines) * columns * sizeof *t->shown);
        memset(t->shown + (rows - lines) * columns, 0xFF, lines * columns * sizeof *t->shown);
        t->drawn_cursor -= (int)(lines * columns);
        if (t->drawn_cursor >= 0)
            t->shown[t->drawn_cursor] = 0xFFFF; /* the cursor moved up with the text */
        else
            t->drawn_cursor = -1;
    }

    int cursor = focused && t->row < rows && t->column < columns ? (int)(t->row * columns + t->column) : -1;
    if (cursor != t->drawn_cursor && t->drawn_cursor >= 0)
        t->shown[t->drawn_cursor] = 0xFFFF; /* rub out the old cursor */
    int cursor_dirty = cursor != t->drawn_cursor;
    for (unsigned i = 0; i < cells; ++i) {
        uint16_t cell = t->cells[i];
        if (cell == t->shown[i])
            continue;
        draw_cell(ox + (int32_t)(i % columns) * 8, oy + (int32_t)(i / columns) * 16, cell);
        t->shown[i] = cell;
        cursor_dirty |= (int)i == cursor;
    }
    if (cursor >= 0 && cursor_dirty) {
        uint8_t attribute = (uint8_t)(t->cells[cursor] >> 8);
        gfx_fill(ox + (int32_t)(cursor % (int)columns) * 8, oy + (int32_t)(cursor / (int)columns) * 16 + 13,
                 8, 2, palette[attribute & 15]);
    }
    t->drawn_cursor = cursor;
}

/* The status text, with a button per terminal on the right. */
static void draw_bar(void)
{
    uint32_t flags = irq_save();
    memcpy(bar, status_text, sizeof bar);
    irq_restore(flags);
    unsigned at = MAX_COLUMNS - (unsigned)count * 3 - 1;
    for (int i = 0; i < count; ++i, at += 3) {
        uint16_t attribute = i == focus ? 0x90 : terms[i]->closing ? 0x18 : 0x17;
        bar[at] = bar[at + 2] = (uint16_t)(' ' | attribute << 8);
        bar[at + 1] = (uint16_t)(('1' + i) | attribute << 8);
    }
    for (unsigned i = 0; i < MAX_COLUMNS; ++i)
        if (bar[i] != bar_shown[i]) {
            draw_cell((int32_t)i * 8, 0, bar[i]);
            bar_shown[i] = bar[i];
        }
}

static void hide_pointer(void)
{
    if (!pointer_drawn)
        return;
    for (int r = 0; r < POINTER_H; ++r)
        for (int c = 0; c < POINTER_W; ++c)
            gfx_put(pointer_x + c, pointer_y + r, under[r * POINTER_W + c]);
    pointer_drawn = 0;
}

static void show_pointer(int32_t x, int32_t y)
{
    pointer_x = x;
    pointer_y = y;
    for (int r = 0; r < POINTER_H; ++r) {
        size_t length = strlen(pointer[r]);
        for (int c = 0; c < POINTER_W; ++c) {
            under[r * POINTER_W + c] = gfx_get(x + c, y + r);
            if ((size_t)c < length && pointer[r][c] != ' ')
                gfx_put(x + c, y + r, pointer[r][c] == 'X' ? 0x000000 : 0xFFFFFF);
        }
    }
    pointer_drawn = 1;
}

static void render(void)
{
    struct mouse_state m;
    mouse_get(&m);
    hide_pointer();
    if (relayout)
        layout();
    draw_bar();
    for (int i = 0; i < count; ++i)
        draw_terminal(terms[i], i == focus);
    if (mouse_present())
        show_pointer(m.x, m.y);
}

void desktop_panic(void)
{
    if (active)
        render();
}

/* ---- terminals ---------------------------------------------------------- */

static void set_focus(int i)
{
    if (i < 0 || i >= count)
        return;
    if (zoomed && i != focus)
        relayout = 1;
    focus = i;
    console_focus(terms[i]);
}

static void first_shell(void)
{
    shell_run(1);
}

static void next_shell(void)
{
    shell_run(0);
}

static struct terminal *open_terminal(int first)
{
    if (count == MAX_TERMINALS)
        return 0;
    struct terminal *t = console_new_terminal(80, 25);
    if (!t)
        return 0;
    t->number = (uint8_t)count;
    terms[count++] = t;
    zoomed = 0;
    set_focus(count - 1);
    layout(); /* size it before its shell prints */

    /* A new task prints where its creator does, so borrow the terminal. */
    struct task *me = task_current();
    uint32_t flags = irq_save();
    me->term = t;
    struct task *shell = task_create("shell", first ? first_shell : next_shell);
    me->term = 0;
    if (shell)
        shell->wait = &t->shell_ended;
    irq_restore(flags);
    if (!shell)
        t->closing = 1, t->shell_ended.done = 1;
    return t;
}

struct finder {
    struct terminal *t;
    uint32_t ids[32];
    int n;
};

static void find_tasks(const struct task *task, void *context)
{
    struct finder *f = context;
    if (task->term == f->t && task->state != TASK_DEAD && f->n < 32)
        f->ids[f->n++] = task->id;
}

/* Once a closing terminal's shell has ended: stop what it started, free it. */
static void reap(int i)
{
    struct terminal *t = terms[i];
    process_terminal_closed(t);
    struct finder f = {t, {0}, 0};
    task_for_each(find_tasks, &f);
    for (int k = 0; k < f.n; ++k)
        task_kill(f.ids[k]);
    for (int k = i; k < count - 1; ++k)
        terms[k] = terms[k + 1];
    --count;
    console_free_terminal(t);
    zoomed = 0;
    relayout = 1;
    int next = focus > i || focus >= count ? focus - 1 : focus;
    if (count)
        set_focus(next < 0 ? 0 : next);
    else
        console_focus(0);
    memset(bar_shown, 0xFF, sizeof bar_shown);
}

static void close_terminal(struct terminal *t)
{
    if (t->closing)
        return;
    t->closing = 1;
    process_terminal_closed(t); /* its programs end; the shell sees `closing` */
    keyboard_wake_terminal(t);
}

static void handle(int key)
{
    switch (key) {
    case '\n': open_terminal(0); break;
    case 'q': if (count) close_terminal(terms[focus]); break;
    case '\t': case KEY_RIGHT: case KEY_DOWN: set_focus((focus + 1) % (count ? count : 1)); break;
    case KEY_BACKTAB: case KEY_LEFT: case KEY_UP: set_focus((focus + count - 1) % (count ? count : 1)); break;
    case 'f': zoomed = !zoomed && count > 1; relayout = 1; break;
    case 'm':
        if (focus > 0) {
            struct terminal *t = terms[focus];
            terms[focus] = terms[0];
            terms[0] = t;
            set_focus(0);
            relayout = 1;
        }
        break;
    default:
        if (key >= '1' && key <= '8')
            set_focus(key - '1');
    }
}

static void click(int32_t x, int32_t y)
{
    if (y < BAR) { /* a terminal's button on the status bar */
        int i = (int)((x / 8 - (MAX_COLUMNS - count * 3 - 1)) / 3);
        if (x / 8 >= MAX_COLUMNS - count * 3 - 1)
            set_focus(i);
        return;
    }
    for (int i = 0; i < count; ++i) {
        struct terminal *t = terms[i];
        if (t->width > 0 && x >= t->x && x < t->x + t->width && y >= t->y && y < t->y + t->height)
            set_focus(i);
    }
}

int desktop_start(void)
{
    /* Keep the boot messages: VGA text memory is gone in graphics mode. */
    struct terminal *text = console_text_terminal();
    static uint16_t boot_log[80 * 24];
    unsigned log_rows = text->rows - text->top, log_row = text->row - text->top;
    memcpy(boot_log, text->cells + text->top * text->columns, sizeof boot_log);
    if (!gfx_init(WIDTH, HEIGHT))
        return 0;
    active = 1;
    console_status_to(status_text, MAX_COLUMNS);
    console_status(" Yiadom OS");
    memset(bar_shown, 0xFF, sizeof bar_shown);
    mouse_set_bounds(WIDTH, HEIGHT);

    /* The first terminal starts with the boot messages from text mode. */
    struct terminal *t = console_new_terminal(80, 25);
    if (!t)
        return active = 0;
    t->number = 0;
    terms[count++] = t;
    console_focus(t);
    layout();
    for (unsigned r = 0; r < log_rows && r < t->rows; ++r)
        for (unsigned c = 0; c < 80 && c < t->columns; ++c)
            t->cells[r * t->columns + c] = boot_log[r * 80 + c];
    t->row = log_row < t->rows ? log_row : t->rows - 1;
    t->column = 0;
    kprintf("  [ ok ] Desktop %ux%u; Alt+Enter opens another terminal\n\n", WIDTH, HEIGHT);

    struct task *me = task_current();
    me->term = t;
    struct task *shell = task_create("shell", first_shell);
    me->term = 0;
    if (shell)
        shell->wait = &t->shell_ended;
    return 1;
}

void desktop_run(void)
{
    for (;;) {
        while (hot_tail != hot_head) {
            handle(hotkeys[hot_tail]);
            hot_tail = (hot_tail + 1) % sizeof hotkeys;
        }
        struct mouse_state m;
        mouse_get(&m);
        if ((m.buttons & MOUSE_LEFT) && !(last_buttons & MOUSE_LEFT))
            click(m.x, m.y);
        last_buttons = m.buttons;
        for (int i = count - 1; i >= 0; --i)
            if (terms[i]->closing && terms[i]->shell_ended.done)
                reap(i);
        render();
        task_sleep(FRAME_MS);
    }
}
