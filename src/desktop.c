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
#include "fs.h"
#include "shell.h"
#include "task.h"
#include "timer.h"
#include "heap.h"

enum {
    WIDTH = 1024, HEIGHT = 768, MAX_TERMINALS = 8,
    BAR = 16, GAP = 4, BORDER = 2, PAD = 3, INSET = BORDER + PAD,
    TITLE = 16, HEAD = BORDER + TITLE + 2, /* the title bar, and where the inside starts */
    BUTTON = 24, MENU_W = 27 * 8, MENU_ROW = 20,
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
/* A panel over the tiles: the Alt+H key list or the menu. */
enum { NOTHING, HELP, MENU };
static volatile int overlay;
static int overlay_drawn, menu_selected, menu_sure;
/* The text selected with the mouse, as cells of one terminal. */
static struct terminal *selection;
static int select_from, select_to, dragging;
static char *clipboard, *paste_text; /* paste_text: still being typed into paste_to */
static uint32_t clipboard_length, paste_length, paste_at;
static struct terminal *paste_to;
static struct terminal *background; /* never shown: where the menu's programs print */
static int32_t pointer_x, pointer_y;
static uint32_t under[POINTER_W * POINTER_H], last_buttons;
static uint16_t bar[MAX_COLUMNS], bar_shown[MAX_COLUMNS];
static uint16_t status_text[MAX_COLUMNS]; /* the status task writes here */
static struct terminal *pending[MAX_TERMINALS], *captured;
static int pending_count;
static uint32_t mouse_buttons;
static volatile uint8_t hotkeys[16];
static volatile unsigned hot_head, hot_tail;
static char *requested; /* a command for a new terminal, from a program */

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

int desktop_takes_keys(void)
{
    return overlay;
}

int desktop_cell_at(const struct terminal *t, int32_t *x, int32_t *y)
{
    if (!active || t->width <= 0)
        return 0;
    int32_t dx = *x - (t->x + INSET), dy = *y - (t->y + HEAD);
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
    if (w <= 0 || t->is_window)
        return;
    unsigned columns = (unsigned)(w - 2 * INSET) / 8, rows = (unsigned)(h - HEAD - INSET) / 16;
    if (columns != t->columns || rows != t->rows)
        console_resize(t, columns, rows);
}

/* The main terminal on the left, the others stacked on the right. */
static void layout(void)
{
    int32_t top = BAR + GAP, w = WIDTH - 2 * GAP, h = HEIGHT - top - GAP;
    gfx_fill(0, BAR, WIDTH, HEIGHT - BAR, BACKGROUND);
    overlay_drawn = 0; /* the panel, if shown, is drawn again on top */
    selection = 0;
    for (int i = 0; i < count; ++i)
        place(terms[i], 0, 0, 0, 0);
    if (count == 0) {
        const char *hint = "Nothing is open. Click Menu at the top left, or press Alt+Shift+Enter for a terminal.";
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

/* The tile's number and name, with full-screen and close buttons. */
static void draw_title(struct terminal *t, int i, int focused)
{
    uint8_t look = (uint8_t)(1 | focused << 1 | zoomed << 2 | (count > 1) << 3 | i << 4);
    if (t->width <= 0 || look == t->title_shown)
        return;
    t->title_shown = look;
    int32_t x = t->x + BORDER, y = t->y + BORDER, right = t->x + t->width - BORDER;
    uint32_t back = focused ? palette[1] : EDGE, ink = palette[focused ? 15 : 7];
    char number[4] = {(char)('1' + i), 0, 0, 0};
    gfx_fill(x, y, right - x, TITLE, back);
    gfx_text(x + 8, y, number, ink, back);
    gfx_text(x + 24, y, t->title, ink, back);
    gfx_glyph(right - BUTTON + 8, y, 'X', ink, back);
    if (count > 1)
        gfx_glyph(right - 2 * BUTTON + 8, y, zoomed ? 0x1F : 0x1E, ink, back); /* triangles */
}

static void draw_terminal(struct terminal *t, int focused)
{
    if (t->width <= 0)
        return;
    if (t->is_window) { /* its program draws the inside */
        if (t->repaint) {
            uint32_t flags = irq_save();
            gfx_fill(t->x + BORDER, t->y + BORDER, t->width - 2 * BORDER, t->height - 2 * BORDER, palette[0]);
            t->repaint = t->title_shown = 0;
            t->redraw = 1;
            irq_restore(flags);
        }
        gfx_frame(t->x, t->y, t->width, t->height, BORDER, focused ? FOCUS_EDGE : EDGE);
        return;
    }
    int32_t ox = t->x + INSET, oy = t->y + HEAD;
    unsigned columns = t->columns, rows = t->rows, cells = columns * rows;
    if (t->repaint) {
        gfx_fill(t->x + BORDER, t->y + BORDER, t->width - 2 * BORDER, t->height - 2 * BORDER, palette[0]);
        memset(t->shown, 0xFF, cells * sizeof *t->shown);
        t->drawn_cursor = -1;
        t->scrolled = 0;
        t->repaint = t->title_shown = 0;
    }
    gfx_frame(t->x, t->y, t->width, t->height, BORDER, focused ? FOCUS_EDGE : EDGE);

    /* Text that scrolled moves on the screen too: no need to redraw it. */
    uint32_t flags = irq_save();
    unsigned lines = t->scrolled;
    t->scrolled = 0;
    irq_restore(flags);
    if (selection == t && lines) { /* it moves with its text */
        select_from -= (int)(lines * columns);
        select_to -= (int)(lines * columns);
        if (select_from < 0 || select_to < 0)
            selection = 0;
    }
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
    int marked = selection == t && select_from != select_to;
    int first = select_from < select_to ? select_from : select_to, last = select_from + select_to - first;
    for (unsigned i = 0; i < cells; ++i) {
        uint16_t cell = t->cells[i];
        if (marked && (int)i >= first && (int)i <= last)
            cell = (uint16_t)((cell & 0xFF) | 0x7000);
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

/* The Menu button, the status text and a button per tile on the right. */
static void draw_bar(void)
{
    uint32_t flags = irq_save();
    memcpy(bar + 6, status_text, sizeof bar - 6 * sizeof *bar);
    irq_restore(flags);
    for (unsigned i = 0; i < 6; ++i)
        bar[i] = (uint16_t)(" Menu "[i] | (overlay == MENU ? 0xF0 : 0x9F) << 8);
    unsigned at = MAX_COLUMNS - (unsigned)count * 3 - 1;
    for (int i = 0; i < count; ++i, at += 3) {
        uint16_t attribute = i == focus ? 0x90 : terms[i]->closing ? 0x18 : 0x17;
        bar[at] = bar[at + 2] = (uint16_t)(' ' | attribute << 8);
        bar[at + 1] = (uint16_t)(('1' + i) | attribute << 8);
    }
    /* a reminder of the help key, where the status text leaves room */
    static const char reminder[] = "Alt+H help";
    unsigned start = MAX_COLUMNS - (unsigned)count * 3 - 2 - (sizeof reminder - 1);
    int room = 1;
    for (unsigned i = start - 1; i < start + sizeof reminder - 1; ++i)
        if ((bar[i] & 0xFF) != ' ')
            room = 0;
    if (room)
        for (unsigned i = 0; i < sizeof reminder - 1; ++i)
            bar[start + i] = (uint16_t)(reminder[i] | ((bar[start + i] >> 8 & 0xF0) | 0x0B) << 8);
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

static const char *const help_lines[] = {
    "Yiadom desktop: keys and mouse",
    "",
    "Alt+A            the menu (or click Menu, top left)",
    "Alt+Shift+Enter  open a terminal (up to 8 tiles);",
    "                 Alt+Enter too, where QEMU lets it through",
    "Alt+Q            close this tile (or its X button)",
    "Alt+F            full screen and back (or its triangle)",
    "Alt+Tab          next tile; Alt+Shift+Tab goes back",
    "Alt+arrows, 1-8  move between tiles, or click one",
    "Alt+M            make this tile the big one on the left",
    "Alt+H            show or hide this list",
    "",
    "Drag the mouse   select text in a terminal and copy it",
    "Alt+V            paste it here (or click the right button)",
    "Ctrl+C           stop the program in this terminal",
    "",
    "Type 'help' in a terminal for commands.",
    "In QEMU: click into the window first so Windows",
    "doesn't take Alt+Tab; Ctrl+Alt+G frees the mouse.",
};

static void draw_help(void)
{
    enum { LINES = sizeof help_lines / sizeof help_lines[0], PANEL_W = 64 * 8, PANEL_H = (LINES + 4) * 16 };
    int32_t x = (WIDTH - PANEL_W) / 2, y = (HEIGHT - PANEL_H) / 2;
    gfx_fill(x, y, PANEL_W, PANEL_H, palette[0]);
    gfx_frame(x, y, PANEL_W, PANEL_H, BORDER, FOCUS_EDGE);
    for (int i = 0; i < LINES; ++i)
        gfx_text(x + 3 * 8, y + (i + 1) * 16 + 8, help_lines[i], i == 0 ? FOCUS_EDGE : palette[7], palette[0]);
    gfx_text(x + 3 * 8, y + PANEL_H - 24, "Press any key or click to close.", palette[8], palette[0]);
}

/* What the menu offers: programs with windows, then the desktop's own. */
enum { M_TERMINAL = 5, M_KEYS = 7, M_RESTART, M_SHUT_DOWN, MENU_ITEMS };
static const struct {
    const char *label, *command;
} menu[MENU_ITEMS] = {
    {"Files", "files"}, {"Editor (vi)", "vi"}, {"Paint", "paint"}, {"Clock", "clock"}, {"Snake", "snake"},
    {"Terminal", 0}, {"Welcome tour", "welcome"}, {"Keys and mouse", 0}, {"Restart", 0}, {"Shut down", 0},
};

static int tiles_full(void)
{
    return count + pending_count >= MAX_TERMINALS;
}

static void draw_menu(void)
{
    gfx_fill(0, BAR, MENU_W, MENU_ITEMS * MENU_ROW + 8, EDGE);
    gfx_frame(0, BAR, MENU_W, MENU_ITEMS * MENU_ROW + 8, 1, FOCUS_EDGE);
    for (int i = 0; i < MENU_ITEMS; ++i) {
        int32_t y = BAR + 4 + i * MENU_ROW;
        uint32_t back = i == menu_selected ? palette[1] : EDGE;
        const char *label = menu[i].label;
        if (menu_sure && i == menu_selected)
            label = "Sure? Choose it again";
        else if (i < M_KEYS && tiles_full() && i == menu_selected)
            label = "Close a tile first";
        gfx_fill(4, y, MENU_W - 8, MENU_ROW, back);
        gfx_text(16, y + 2, label, palette[i < M_KEYS && tiles_full() ? (i == menu_selected ? 14 : 8) : 15], back);
    }
}

/* The menu item under a point, or -1. */
static int menu_at(int32_t x, int32_t y)
{
    int32_t row = y - BAR - 4;
    return x >= 0 && x < MENU_W && row >= 0 && row < MENU_ITEMS * MENU_ROW ? row / MENU_ROW : -1;
}

static void menu_select(int i)
{
    if (i == menu_selected)
        return;
    menu_selected = i;
    menu_sure = overlay_drawn = 0;
}

/* Opens a panel, or closes it if it is the one shown (or for NOTHING). */
static void show_overlay(int which)
{
    int old = overlay;
    overlay = which == old ? NOTHING : which;
    overlay_drawn = menu_sure = menu_selected = 0;
    if (old)
        relayout = 1; /* repaint what the panel covered */
}

static void render(void)
{
    struct mouse_state m;
    mouse_get(&m);
    uint32_t flags = irq_save(); /* programs draw in their windows too */
    hide_pointer();
    int laid_out = relayout;
    if (relayout)
        layout();
    irq_restore(flags);
    draw_bar();
    if (overlay == MENU && (m.x != pointer_x || m.y != pointer_y) && menu_at(m.x, m.y) >= 0)
        menu_select(menu_at(m.x, m.y));
    if (!overlay || laid_out) {
        for (int i = 0; i < count; ++i) {
            draw_terminal(terms[i], i == focus);
            draw_title(terms[i], i, i == focus);
        }
    }
    if (overlay && !overlay_drawn) {
        if (overlay == HELP)
            draw_help();
        else
            draw_menu();
        overlay_drawn = 1;
    }
    flags = irq_save();
    if (mouse_present())
        show_pointer(m.x, m.y);
    irq_restore(flags);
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
    strlcopy(t->title, "Terminal", sizeof t->title);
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
    uint32_t flags = irq_save(); /* the mouse interrupt looks at terms[] */
    for (int k = i; k < count - 1; ++k)
        terms[k] = terms[k + 1];
    --count;
    if (captured == t)
        captured = 0;
    if (selection == t)
        selection = 0;
    if (paste_to == t)
        paste_to = 0;
    irq_restore(flags);
    kfree(t->start_command);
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
    if (t->is_window) { /* ask the program; stop it if it hasn't gone in 3 s */
        if (!t->close_asked) {
            t->close_deadline = timer_ticks() + 3 * TIMER_HZ;
            t->close_asked = 1;
        }
        return;
    }
    if (t->closing)
        return;
    t->closing = 1;
    process_terminal_closed(t); /* its programs end; the shell sees `closing` */
    keyboard_wake_terminal(t);
}

static void push_event(struct terminal *t, uint16_t type, int32_t x, int32_t y, uint32_t buttons)
{
    unsigned last = (t->event_head + WINDOW_EVENTS - 1) % WINDOW_EVENTS;
    if (type == EVENT_MOUSE_MOVE && t->event_head != t->event_tail &&
        t->events[last].type == EVENT_MOUSE_MOVE && t->events[last].buttons == buttons) {
        t->events[last].x = (int16_t)x; /* only the latest position matters */
        t->events[last].y = (int16_t)y;
        return;
    }
    unsigned next = (t->event_head + 1) % WINDOW_EVENTS;
    if (next == t->event_tail)
        return;
    t->events[t->event_head] = (struct window_event){type, 0, (int16_t)x, (int16_t)y, buttons};
    t->event_head = next;
}

/* ---- copy and paste ----------------------------------------------------- */

int desktop_clipboard_set(const char *text, uint32_t length)
{
    char *copy = kmalloc(length + 1);
    if (!copy)
        return 0;
    memcpy(copy, text, length);
    uint32_t flags = irq_save();
    char *old = clipboard;
    clipboard = copy;
    clipboard_length = length;
    irq_restore(flags);
    kfree(old);
    return 1;
}

uint32_t desktop_clipboard_get(char *out, uint32_t size)
{
    uint32_t flags = irq_save();
    uint32_t n = clipboard_length < size ? clipboard_length : size;
    if (n)
        memcpy(out, clipboard, n);
    irq_restore(flags);
    return n;
}

/* Copies the selected cells, without the blanks that end each row. A row
   that is full to its last column goes on in the next one. */
static void copy_selection(void)
{
    struct terminal *t = selection;
    if (!t || select_from == select_to)
        return;
    int columns = (int)t->columns;
    int first = select_from < select_to ? select_from : select_to, last = select_from + select_to - first;
    char *text = kmalloc((size_t)(last - first + 2 + (last - first) / columns + 1));
    if (!text)
        return;
    uint32_t n = 0, keep = 0;
    for (int i = first; i <= last; ++i) {
        char c = (char)t->cells[i];
        text[n++] = c ? c : ' ';
        if (text[n - 1] != ' ')
            keep = n;
        if (i % columns == columns - 1 && text[n - 1] == ' ' && i < last) {
            n = keep;
            text[n++] = '\n';
            keep = n;
        }
    }
    desktop_clipboard_set(text, keep);
    kfree(text);
}

/* Into a terminal, as if typed; a program's window is told and asks for it. */
static void paste(struct terminal *t)
{
    if (t->is_window) {
        uint32_t flags = irq_save();
        push_event(t, EVENT_PASTE, 0, 0, 0);
        irq_restore(flags);
        return;
    }
    char *text = clipboard_length ? kmalloc(clipboard_length) : 0;
    if (!text)
        return;
    kfree(paste_text);
    paste_text = text;
    paste_length = desktop_clipboard_get(text, clipboard_length);
    while (paste_length && text[paste_length - 1] == '\n')
        --paste_length; /* so pasting a line doesn't run it yet */
    paste_at = 0;
    paste_to = t;
}

/* Types as much as the terminal's key queue has room for. */
static void paste_more(void)
{
    struct terminal *t = paste_to;
    if (!t)
        return;
    uint32_t flags = irq_save();
    while (paste_at < paste_length && (t->head + 1) % TERMINAL_KEYS != t->tail) {
        char c = paste_text[paste_at++];
        if (c == '\t')
            c = ' ';
        if (c != '\n' && (c < ' ' || c > 126))
            continue;
        t->keys[t->head] = (uint8_t)c;
        t->head = (t->head + 1) % TERMINAL_KEYS;
    }
    if (t->head != t->tail)
        keyboard_wake_terminal(t);
    irq_restore(flags);
    if (paste_at == paste_length)
        paste_to = 0;
}

/* ---- the menu, keys and clicks ------------------------------------------- */

/* Starts a program that opens a window. If that fails, a terminal tries
   it, and its shell says what is wrong. */
static void launch(const char *command)
{
    if (!background)
        background = console_new_terminal(80, 2);
    if (!background || process_launch(command, background) < 0)
        desktop_request_terminal(command);
}

static void choose(int i)
{
    if (i < M_KEYS && tiles_full())
        return;
    if (i >= M_RESTART && !menu_sure) {
        menu_sure = 1;
        overlay_drawn = 0;
        return;
    }
    if (i >= M_RESTART)
        commands_power_off(i == M_RESTART);
    show_overlay(i == M_KEYS ? HELP : NOTHING);
    if (i == M_TERMINAL)
        open_terminal(0);
    else if (menu[i].command)
        launch(menu[i].command);
}

static void toggle_zoom(void)
{
    zoomed = !zoomed && count > 1;
    relayout = 1;
}

static void handle(int key)
{
    if (overlay == HELP || (overlay == MENU && (key == 27 || key == 'a'))) {
        show_overlay(NOTHING);
        return;
    }
    if (overlay == MENU) {
        if (key == KEY_UP || key == KEY_DOWN)
            menu_select((menu_selected + (key == KEY_UP ? MENU_ITEMS - 1 : 1)) % MENU_ITEMS);
        else if (key == '\n')
            choose(menu_selected);
        return;
    }
    switch (key) {
    case 'h': show_overlay(HELP); break;
    case 'a': show_overlay(MENU); break;
    case 'v': if (count) paste(terms[focus]); break;
    case '\n': open_terminal(0); break;
    case 'q': if (count) close_terminal(terms[focus]); break;
    case '\t': case KEY_RIGHT: case KEY_DOWN: set_focus((focus + 1) % (count ? count : 1)); break;
    case KEY_BACKTAB: case KEY_LEFT: case KEY_UP: set_focus((focus + count - 1) % (count ? count : 1)); break;
    case 'f': toggle_zoom(); break;
    case 'm':
        if (focus > 0) {
            uint32_t flags = irq_save();
            struct terminal *t = terms[focus];
            terms[focus] = terms[0];
            terms[0] = t;
            irq_restore(flags);
            set_focus(0);
            relayout = 1;
        }
        break;
    default:
        if (key >= '1' && key <= '8')
            set_focus(key - '1');
    }
}

/* The cell of t under a point, the nearest one if it is outside. */
static int nearest_cell(const struct terminal *t, int32_t x, int32_t y)
{
    int32_t columns = (int32_t)t->columns, rows = (int32_t)t->rows;
    desktop_cell_at(t, &x, &y);
    x = x < 0 ? 0 : x >= columns ? columns - 1 : x;
    y = y < 0 ? 0 : y >= rows ? rows - 1 : y;
    return y * columns + x;
}

static void click(int32_t x, int32_t y, int right)
{
    int on_menu = y < BAR && x < 6 * 8;
    if (overlay) {
        int i = overlay == MENU ? menu_at(x, y) : -1;
        if (i < 0) {
            show_overlay(NOTHING);
        } else {
            menu_select(i);
            choose(i);
        }
        return;
    }
    if (on_menu) {
        show_overlay(MENU);
        return;
    }
    if (y < BAR) { /* a tile's button on the status bar */
        int i = (int)((x / 8 - (MAX_COLUMNS - count * 3 - 1)) / 3);
        if (x / 8 >= MAX_COLUMNS - count * 3 - 1)
            set_focus(i);
        return;
    }
    for (int i = 0; i < count; ++i) {
        struct terminal *t = terms[i];
        if (t->width <= 0 || x < t->x || x >= t->x + t->width || y < t->y || y >= t->y + t->height)
            continue;
        set_focus(i);
        if (y < t->y + HEAD) {
            int32_t from_right = t->x + t->width - BORDER - x;
            if (right)
                return;
            if (from_right <= BUTTON)
                close_terminal(t);
            else if (from_right <= 2 * BUTTON && count > 1)
                toggle_zoom();
        } else if (!t->is_window && !(t->mouse_tick && timer_ticks() - t->mouse_tick < TIMER_HZ)) {
            if (right) {
                paste(t);
            } else {
                selection = t;
                select_from = select_to = nearest_cell(t, x, y);
                dragging = 1;
            }
        }
        return;
    }
}

/* ---- program windows -------------------------------------------------- */

int desktop_request_terminal(const char *command)
{
    if (!active || count == MAX_TERMINALS)
        return -1;
    size_t n = strlen(command);
    char *copy = kmalloc(n + 1);
    if (!copy)
        return -1;
    memcpy(copy, command, n + 1);
    uint32_t flags = irq_save();
    char *old = requested;
    requested = copy;
    irq_restore(flags);
    kfree(old);
    return 0;
}

struct terminal *desktop_window_open(struct task *owner)
{
    if (!active)
        return 0;
    struct terminal *t = kzalloc(sizeof *t);
    if (!t)
        return 0;
    t->is_window = 1;
    t->owner = owner;
    strlcopy(t->title, owner->name, sizeof t->title);
    t->drawn_cursor = -1;
    uint32_t flags = irq_save();
    if (count + pending_count >= MAX_TERMINALS) {
        irq_restore(flags);
        kfree(t);
        return 0;
    }
    pending[pending_count++] = t; /* the desktop task gives it a tile */
    irq_restore(flags);
    return t;
}

static void adopt_windows(void)
{
    uint32_t flags = irq_save();
    for (int i = 0; i < pending_count; ++i)
        terms[count++] = pending[i];
    int added = pending_count;
    pending_count = 0;
    irq_restore(flags);
    if (added) {
        zoomed = 0;
        set_focus(count - 1);
        relayout = 1;
    }
}

void desktop_window_closed(struct terminal *t)
{
    uint32_t flags = irq_save();
    t->owner = 0;
    t->closing = 1;
    t->shell_ended.done = 1; /* the desktop frees it */
    irq_restore(flags);
}

static int inside(int32_t v, int32_t limit)
{
    return v >= 0 && v < limit;
}

/* Bresenham's line, one pixel at a time, clipped to the window. */
static void window_line(int32_t ox, int32_t oy, int32_t cw, int32_t ch, const struct window_draw *d)
{
    int32_t x = d->x, y = d->y, dx = d->w - x, dy = d->h - y;
    int32_t sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    dx = dx < 0 ? -dx : dx;
    dy = dy < 0 ? -dy : dy;
    int32_t error = dx - dy;
    for (int steps = 0; steps < 4096; ++steps) {
        if (inside(x, cw) && inside(y, ch))
            gfx_put(ox + x, oy + y, d->color);
        if (x == d->w && y == d->h)
            break;
        int32_t e2 = 2 * error;
        if (e2 > -dy) { error -= dy; x += sx; }
        if (e2 < dx) { error += dx; y += sy; }
    }
}

void desktop_window_draw(struct terminal *t, const struct window_draw *d, uint32_t n)
{
    uint32_t flags = irq_save();
    if (t->width > 0 && !t->repaint && !overlay) { /* else a redraw event is on its way */
        int32_t ox = t->x + INSET, oy = t->y + HEAD;
        int32_t cw = t->width - 2 * INSET, ch = t->height - HEAD - INSET;
        int shown = pointer_drawn;
        int32_t px = pointer_x, py = pointer_y;
        if (shown)
            hide_pointer();
        for (uint32_t i = 0; i < n; ++i, ++d) {
            if (d->op == DRAW_FILL) {
                int32_t x0 = d->x < 0 ? 0 : d->x, y0 = d->y < 0 ? 0 : d->y;
                int32_t x1 = d->x + d->w > cw ? cw : d->x + d->w;
                int32_t y1 = d->y + d->h > ch ? ch : d->y + d->h;
                if (x1 > x0 && y1 > y0)
                    gfx_fill(ox + x0, oy + y0, x1 - x0, y1 - y0, d->color);
            } else if (d->op == DRAW_LINE) {
                window_line(ox, oy, cw, ch, d);
            } else if (d->op == DRAW_TEXT) {
                for (uint32_t k = 0; k < d->length; ++k) {
                    int32_t x = d->x + (int32_t)k * 8;
                    if (x >= 0 && x + 8 <= cw && d->y >= 0 && d->y + 16 <= ch)
                        gfx_glyph(ox + x, oy + d->y, (uint8_t)d->text[k], d->color, d->background);
                }
            }
        }
        if (shown)
            show_pointer(px, py);
    }
    irq_restore(flags);
}

int desktop_window_wait(struct terminal *t, struct window_event *e, uint32_t timeout_ms)
{
    uint32_t start = timer_milliseconds();
    for (;;) {
        memset(e, 0, sizeof *e);
        uint32_t flags = irq_save();
        if (t->redraw && t->width > 0) {
            e->type = EVENT_REDRAW;
            e->x = (int16_t)(t->width - 2 * INSET);
            e->y = (int16_t)(t->height - HEAD - INSET);
            t->redraw = 0;
        } else if (t->close_asked && !t->close_sent) {
            e->type = EVENT_CLOSE;
            t->close_sent = 1;
        } else if (t->event_tail != t->event_head) {
            *e = t->events[t->event_tail];
            t->event_tail = (t->event_tail + 1) % WINDOW_EVENTS;
        } else if (t->tail != t->head) { /* typed while it had the focus */
            e->type = EVENT_KEY;
            e->key = t->keys[t->tail];
            t->tail = (t->tail + 1) % TERMINAL_KEYS;
        }
        irq_restore(flags);
        if (e->type)
            return 1;
        if (timeout_ms != 0xFFFFFFFF && timer_milliseconds() - start >= timeout_ms)
            return 0;
        task_sleep(10);
    }
}

/* Every mouse packet (an interrupt): to the window under the pointer, or
   the one a button was pressed in until it is let go. */
static int desktop_mouse(void)
{
    struct mouse_state m;
    mouse_get(&m);
    struct terminal *t = captured;
    for (int i = 0; !t && !overlay && i < count; ++i) {
        struct terminal *w = terms[i];
        if (w->is_window && w->width > 0 && m.x >= w->x + INSET && m.x < w->x + w->width - INSET &&
            m.y >= w->y + HEAD && m.y < w->y + w->height - INSET)
            t = w;
    }
    if (t && !t->closing) {
        uint32_t pressed = m.buttons & ~mouse_buttons, released = mouse_buttons & ~m.buttons;
        uint16_t type = pressed ? EVENT_MOUSE_DOWN : released ? EVENT_MOUSE_UP : EVENT_MOUSE_MOVE;
        push_event(t, type, m.x - (t->x + INSET), m.y - (t->y + HEAD), m.buttons);
    }
    captured = m.buttons && t ? t : 0;
    mouse_buttons = m.buttons;
    return keyboard_wake();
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
    mouse_on_event(desktop_mouse);

    /* The first terminal starts with the boot messages from text mode. */
    struct terminal *t = console_new_terminal(80, 25);
    if (!t)
        return active = 0;
    t->number = 0;
    strlcopy(t->title, "Terminal", sizeof t->title);
    terms[count++] = t;
    console_focus(t);
    layout();
    for (unsigned r = 0; r < log_rows && r < t->rows; ++r)
        for (unsigned c = 0; c < 80 && c < t->columns; ++c)
            t->cells[r * t->columns + c] = boot_log[r * 80 + c];
    t->row = log_row < t->rows ? log_row : t->rows - 1;
    t->column = 0;
    kprintf("  [ ok ] Desktop %ux%u; Alt+H shows its keys\n\n", WIDTH, HEIGHT);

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
    if (!fs_lookup(0, "/etc/welcome-seen"))
        launch("welcome"); /* until it is told not to come back */
    for (;;) {
        while (hot_tail != hot_head) {
            handle(hotkeys[hot_tail]);
            hot_tail = (hot_tail + 1) % sizeof hotkeys;
        }
        struct mouse_state m;
        mouse_get(&m);
        uint32_t pressed = m.buttons & ~last_buttons;
        if (pressed & (MOUSE_LEFT | MOUSE_RIGHT))
            click(m.x, m.y, !(pressed & MOUSE_LEFT));
        if (dragging && selection)
            select_to = nearest_cell(selection, m.x, m.y);
        if (dragging && !(m.buttons & MOUSE_LEFT)) {
            dragging = 0;
            copy_selection();
        }
        last_buttons = m.buttons;
        paste_more();
        adopt_windows();
        uint32_t flags = irq_save();
        char *command = requested;
        requested = 0;
        irq_restore(flags);
        if (command) {
            if (overlay)
                show_overlay(NOTHING);
            struct terminal *t = open_terminal(0);
            if (t && !t->closing)
                t->start_command = command;
            else
                kfree(command);
        }
        for (int i = count - 1; i >= 0; --i) {
            struct terminal *t = terms[i];
            uint32_t flags = irq_save();
            if (t->is_window && t->close_asked && !t->closing && t->owner &&
                (int32_t)(timer_ticks() - t->close_deadline) > 0)
                task_finish(t->owner, -9); /* it ignored the close: stop it */
            irq_restore(flags);
            if (t->closing && t->shell_ended.done)
                reap(i);
        }
        render();
        task_sleep(FRAME_MS);
    }
}
