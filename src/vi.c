#include "vi.h"
#include "console.h"
#include "fs.h"
#include "heap.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"

enum {
    UNDO_DEPTH = 32, INPUT_MAX = 64, TAB_WIDTH = 4, ESC = 27,
    TEXT_COLOR = 0x07, TILDE_COLOR = 0x09, NUMBER_COLOR = 0x06,
    STATUS_COLOR = 0x07, MODE_COLOR = 0x0E, ERROR_COLOR = 0x4F,
};

enum mode { NORMAL, INSERT, COMMAND, SEARCH };

struct line {
    char *text;
    uint32_t length, capacity;
};

struct snapshot {
    char *data;
    uint32_t length, row, col;
};

static struct editor {
    struct line *lines;
    uint32_t count, capacity;
    uint32_t row, col, want_col, top, left;
    uint32_t cols, text_rows;  /* the terminal's size; the status line is below */
    enum mode mode;
    int dirty, numbers, quit;
    struct fs_node *cwd;
    char path[FS_PATH_MAX];
    char message[MAX_COLUMNS + 1];
    int message_is_error;
    char input[INPUT_MAX];  /* text after : or / */
    uint32_t input_length;
    char search[INPUT_MAX]; /* last search pattern */
    char *reg;              /* yank register */
    uint32_t reg_length;
    int reg_linewise;       /* 1: whole lines, each ending in '\n' */
    struct snapshot undo[UNDO_DEPTH];
    uint32_t undo_count;
} E;

/* ---- messages --------------------------------------------------------- */

static void say(const char *text)
{
    strlcopy(E.message, text, sizeof E.message);
    E.message_is_error = 0;
}

static void complain(const char *text)
{
    strlcopy(E.message, text, sizeof E.message);
    E.message_is_error = 1;
}

/* ---- lines and the buffer --------------------------------------------- */

static int line_reserve(struct line *l, uint32_t needed)
{
    if (needed <= l->capacity)
        return 1;
    uint32_t capacity = l->capacity ? l->capacity : 16;
    while (capacity < needed)
        capacity *= 2;
    char *grown = kmalloc(capacity);
    if (!grown) {
        complain("Out of memory");
        return 0;
    }
    if (l->length)
        memcpy(grown, l->text, l->length);
    kfree(l->text);
    l->text = grown;
    l->capacity = capacity;
    return 1;
}

static int line_insert(struct line *l, uint32_t at, const char *text, uint32_t n)
{
    if (!line_reserve(l, l->length + n))
        return 0;
    memmove(l->text + at + n, l->text + at, l->length - at);
    memcpy(l->text + at, text, n);
    l->length += n;
    return 1;
}

static void line_delete(struct line *l, uint32_t at, uint32_t n)
{
    if (at >= l->length)
        return;
    if (n > l->length - at)
        n = l->length - at;
    memmove(l->text + at, l->text + at + n, l->length - at - n);
    l->length -= n;
}

static int insert_line(uint32_t index, const char *text, uint32_t n)
{
    if (E.count == E.capacity) {
        uint32_t capacity = E.capacity ? E.capacity * 2 : 64;
        struct line *grown = kmalloc(capacity * sizeof *grown);
        if (!grown) {
            complain("Out of memory");
            return 0;
        }
        if (E.count)
            memcpy(grown, E.lines, E.count * sizeof *grown);
        kfree(E.lines);
        E.lines = grown;
        E.capacity = capacity;
    }
    struct line fresh;
    fresh.text = 0;
    fresh.length = fresh.capacity = 0;
    if (n && !line_insert(&fresh, 0, text, n))
        return 0;
    memmove(E.lines + index + 1, E.lines + index, (E.count - index) * sizeof *E.lines);
    E.lines[index] = fresh;
    ++E.count;
    return 1;
}

static void delete_lines(uint32_t index, uint32_t n)
{
    if (index >= E.count)
        return;
    if (n > E.count - index)
        n = E.count - index;
    for (uint32_t i = 0; i < n; ++i)
        kfree(E.lines[index + i].text);
    memmove(E.lines + index, E.lines + index + n, (E.count - index - n) * sizeof *E.lines);
    E.count -= n;
    if (!E.count)
        insert_line(0, "", 0); /* a buffer always has at least one line */
}

static void free_buffer(void)
{
    for (uint32_t i = 0; i < E.count; ++i)
        kfree(E.lines[i].text);
    kfree(E.lines);
    E.lines = 0;
    E.count = E.capacity = 0;
}

static void load_text(const char *data, uint32_t length)
{
    free_buffer();
    uint32_t start = 0;
    for (uint32_t i = 0; i < length; ++i) {
        if (data[i] == '\n') {
            insert_line(E.count, data + start, i - start);
            start = i + 1;
        }
    }
    if (start < length)
        insert_line(E.count, data + start, length - start);
    if (!E.count)
        insert_line(0, "", 0);
}

/* Joins the buffer into one block, each line ending in '\n'. */
static char *serialize(uint32_t *length)
{
    uint32_t total = 0;
    for (uint32_t i = 0; i < E.count; ++i)
        total += E.lines[i].length + 1;
    char *data = kmalloc(total ? total : 1);
    if (!data)
        return 0;
    uint32_t at = 0;
    for (uint32_t i = 0; i < E.count; ++i) {
        memcpy(data + at, E.lines[i].text, E.lines[i].length);
        at += E.lines[i].length;
        data[at++] = '\n';
    }
    *length = total;
    return data;
}

/* ---- undo ------------------------------------------------------------- */

static void save_undo(void)
{
    struct snapshot s;
    s.data = serialize(&s.length);
    if (!s.data)
        return;
    s.row = E.row;
    s.col = E.col;
    if (E.undo_count == UNDO_DEPTH) {
        kfree(E.undo[0].data);
        memmove(E.undo, E.undo + 1, (UNDO_DEPTH - 1) * sizeof *E.undo);
        --E.undo_count;
    }
    E.undo[E.undo_count++] = s;
}

static void undo(void)
{
    if (!E.undo_count) {
        say("Already at oldest change");
        return;
    }
    struct snapshot s = E.undo[--E.undo_count];
    load_text(s.data, s.length);
    kfree(s.data);
    E.row = s.row < E.count ? s.row : E.count - 1;
    E.col = s.col;
    E.dirty = 1;
    say(E.undo_count ? "Undone" : "Undone (oldest change)");
}

/* ---- register (yank and put) ------------------------------------------ */

static void set_register(const char *data, uint32_t length, int linewise)
{
    char *copy = kmalloc(length ? length : 1);
    if (!copy) {
        complain("Out of memory");
        return;
    }
    memcpy(copy, data, length);
    kfree(E.reg);
    E.reg = copy;
    E.reg_length = length;
    E.reg_linewise = linewise;
}

static void yank_lines(uint32_t first, uint32_t n)
{
    if (n > E.count - first)
        n = E.count - first;
    uint32_t total = 0;
    for (uint32_t i = 0; i < n; ++i)
        total += E.lines[first + i].length + 1;
    char *data = kmalloc(total ? total : 1);
    if (!data) {
        complain("Out of memory");
        return;
    }
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; ++i) {
        struct line *l = &E.lines[first + i];
        memcpy(data + at, l->text, l->length);
        at += l->length;
        data[at++] = '\n';
    }
    kfree(E.reg);
    E.reg = data;
    E.reg_length = total;
    E.reg_linewise = 1;
}

/* ---- cursor ----------------------------------------------------------- */

static struct line *current(void)
{
    return &E.lines[E.row];
}

static void clamp(void)
{
    if (E.row >= E.count)
        E.row = E.count - 1;
    uint32_t length = current()->length;
    uint32_t max = (E.mode == INSERT || !length) ? length : length - 1;
    if (E.col > max)
        E.col = max;
}

static uint32_t first_nonblank(uint32_t row)
{
    struct line *l = &E.lines[row];
    uint32_t c = 0;
    while (c < l->length && (l->text[c] == ' ' || l->text[c] == '\t'))
        ++c;
    return c;
}

static int char_class(char c)
{
    if (c == ' ' || c == '\t')
        return 0;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')
        return 1;
    return 2;
}

static void word_forward(void)
{
    struct line *l = current();
    if (E.col < l->length) {
        int cls = char_class(l->text[E.col]);
        if (cls)
            while (E.col < l->length && char_class(l->text[E.col]) == cls)
                ++E.col;
    }
    for (;;) {
        l = current();
        while (E.col < l->length && char_class(l->text[E.col]) == 0)
            ++E.col;
        if (E.col < l->length)
            return;
        if (E.row + 1 >= E.count) {
            E.col = l->length ? l->length - 1 : 0;
            return;
        }
        ++E.row;
        E.col = 0;
        if (!current()->length)
            return; /* an empty line counts as a word */
    }
}

static int step_back(void)
{
    if (E.col > 0) {
        --E.col;
        return 1;
    }
    if (E.row == 0)
        return 0;
    --E.row;
    E.col = current()->length ? current()->length - 1 : 0;
    return 1;
}

static void word_back(void)
{
    if (!step_back())
        return;
    for (;;) {
        struct line *l = current();
        if (!l->length)
            return;
        if (char_class(l->text[E.col]) != 0)
            break;
        if (!step_back())
            return;
    }
    struct line *l = current();
    int cls = char_class(l->text[E.col]);
    while (E.col > 0 && char_class(l->text[E.col - 1]) == cls)
        --E.col;
}

/* ---- editing commands ------------------------------------------------- */

static void delete_chars(uint32_t n, int before)
{
    struct line *l = current();
    uint32_t start = E.col;
    if (before) {
        if (n > E.col)
            n = E.col;
        start = E.col - n;
    } else if (n > l->length - E.col) {
        n = l->length - E.col;
    }
    if (!n)
        return;
    save_undo();
    set_register(l->text + start, n, 0);
    line_delete(l, start, n);
    E.col = start;
    E.dirty = 1;
}

/* dw: delete to the start of the next word, staying on this line. */
static void delete_words(uint32_t n)
{
    struct line *l = current();
    uint32_t end = E.col;
    for (uint32_t i = 0; i < n && end < l->length; ++i) {
        int cls = char_class(l->text[end]);
        if (cls)
            while (end < l->length && char_class(l->text[end]) == cls)
                ++end;
        while (end < l->length && char_class(l->text[end]) == 0)
            ++end;
    }
    if (end > E.col) {
        save_undo();
        set_register(l->text + E.col, end - E.col, 0);
        line_delete(l, E.col, end - E.col);
        E.dirty = 1;
    }
}

static void delete_to_end(void)
{
    struct line *l = current();
    if (E.col >= l->length)
        return;
    save_undo();
    set_register(l->text + E.col, l->length - E.col, 0);
    l->length = E.col;
    E.dirty = 1;
}

static void delete_line_range(uint32_t n)
{
    save_undo();
    yank_lines(E.row, n);
    if (n > E.count - E.row)
        n = E.count - E.row;
    delete_lines(E.row, n);
    if (E.row >= E.count)
        E.row = E.count - 1;
    E.col = first_nonblank(E.row);
    E.dirty = 1;
    if (n > 2) {
        char text[40];
        ksnprintf(text, sizeof text, "%u fewer lines", n);
        say(text);
    }
}

static void join_lines(uint32_t n)
{
    if (n < 2)
        n = 2;
    if (E.row + 1 >= E.count)
        return;
    save_undo();
    for (uint32_t i = 1; i < n && E.row + 1 < E.count; ++i) {
        struct line *l = current();
        struct line *next = &E.lines[E.row + 1];
        uint32_t skip = first_nonblank(E.row + 1);
        uint32_t join_at = l->length;
        if (l->length && next->length > skip && !line_insert(l, l->length, " ", 1))
            return;
        if (!line_insert(l, l->length, next->text + skip, next->length - skip))
            return;
        delete_lines(E.row + 1, 1);
        E.col = join_at;
    }
    E.dirty = 1;
}

static void put(int before)
{
    if (!E.reg) {
        complain("Nothing to put");
        return;
    }
    save_undo();
    if (E.reg_linewise) {
        uint32_t at = before ? E.row : E.row + 1;
        uint32_t first = at, start = 0;
        for (uint32_t i = 0; i < E.reg_length; ++i) {
            if (E.reg[i] == '\n') {
                if (!insert_line(at++, E.reg + start, i - start))
                    break;
                start = i + 1;
            }
        }
        E.row = first;
        E.col = first_nonblank(first);
    } else {
        struct line *l = current();
        uint32_t at = (before || !l->length) ? E.col : E.col + 1;
        if (line_insert(l, at, E.reg, E.reg_length))
            E.col = at + E.reg_length - 1;
    }
    E.dirty = 1;
}

static void open_line(int above)
{
    save_undo();
    uint32_t at = above ? E.row : E.row + 1;
    if (!insert_line(at, "", 0))
        return;
    E.row = at;
    E.col = 0;
    E.mode = INSERT;
    E.dirty = 1;
}

/* ---- insert mode ------------------------------------------------------ */

static void insert_key(int key)
{
    struct line *l = current();
    switch (key) {
    case ESC:
        E.mode = NORMAL;
        if (E.col > 0)
            --E.col;
        return;
    case '\n': {
        if (!insert_line(E.row + 1, l->text + E.col, l->length - E.col))
            return;
        E.lines[E.row].length = E.col; /* `l` may have moved */
        ++E.row;
        E.col = 0;
        E.dirty = 1;
        return;
    }
    case '\b':
        if (E.col > 0) {
            line_delete(l, --E.col, 1);
        } else if (E.row > 0) {
            struct line *prev = &E.lines[E.row - 1];
            uint32_t join_at = prev->length;
            if (!line_insert(prev, prev->length, l->text, l->length))
                return;
            delete_lines(E.row, 1);
            --E.row;
            E.col = join_at;
        }
        E.dirty = 1;
        return;
    case KEY_DELETE:
        if (E.col < l->length) {
            line_delete(l, E.col, 1);
        } else if (E.row + 1 < E.count) {
            struct line *next = &E.lines[E.row + 1];
            if (!line_insert(l, l->length, next->text, next->length))
                return;
            delete_lines(E.row + 1, 1);
        }
        E.dirty = 1;
        return;
    case '\t':
        if (line_insert(l, E.col, "    ", TAB_WIDTH)) {
            E.col += TAB_WIDTH;
            E.dirty = 1;
        }
        return;
    case KEY_LEFT: if (E.col) --E.col; return;
    case KEY_RIGHT: if (E.col < l->length) ++E.col; return;
    case KEY_UP: if (E.row) --E.row; return;
    case KEY_DOWN: if (E.row + 1 < E.count) ++E.row; return;
    case KEY_HOME: E.col = 0; return;
    case KEY_END: E.col = l->length; return;
    default:
        if (key >= ' ' && key < 127) {
            char c = (char)key;
            if (line_insert(l, E.col, &c, 1)) {
                ++E.col;
                E.dirty = 1;
            }
        }
    }
}

/* ---- files ------------------------------------------------------------ */

static int save(const char *path)
{
    if (!path || !path[0]) {
        complain("No file name (use :w name)");
        return 0;
    }
    struct fs_node *file = fs_lookup(E.cwd, path);
    int result = FS_OK;
    if (!file)
        result = fs_create(E.cwd, path, 0, &file);
    uint32_t length = 0;
    char *data = 0;
    if (result == FS_OK) {
        data = serialize(&length);
        result = data ? fs_write(file, data, length, 0) : FS_NO_MEMORY;
    }
    kfree(data);
    char text[MAX_COLUMNS + 1];
    if (result != FS_OK) {
        ksnprintf(text, sizeof text, "\"%s\": %s", path, fs_error(result));
        complain(text);
        return 0;
    }
    ksnprintf(text, sizeof text, "\"%s\" %uL, %uB written", path, E.count, length);
    say(text);
    E.dirty = 0;
    return 1;
}

/* ---- : commands and / search ------------------------------------------ */

static void search(int forward)
{
    if (!E.search[0]) {
        complain("No previous search");
        return;
    }
    uint32_t n = (uint32_t)strlen(E.search);
    uint32_t row = E.row, col = E.col;
    for (uint32_t step = 0; step <= E.count; ++step) {
        struct line *l = &E.lines[row];
        if (forward) {
            uint32_t from = step == 0 ? col + 1 : 0;
            for (uint32_t c = from; c + n <= l->length; ++c) {
                if (!memcmp(l->text + c, E.search, n)) {
                    if (row < E.row || (row == E.row && c <= E.col))
                        say("search hit BOTTOM, continuing at TOP");
                    else
                        E.message[0] = 0;
                    E.row = row;
                    E.col = c;
                    return;
                }
            }
            row = row + 1 < E.count ? row + 1 : 0;
        } else {
            uint32_t limit = step == 0 ? col : l->length + 1;
            for (uint32_t c = limit; c-- > 0;) {
                if (c + n <= l->length && !memcmp(l->text + c, E.search, n)) {
                    if (row > E.row || (row == E.row && c >= E.col))
                        say("search hit TOP, continuing at BOTTOM");
                    else
                        E.message[0] = 0;
                    E.row = row;
                    E.col = c;
                    return;
                }
            }
            row = row > 0 ? row - 1 : E.count - 1;
        }
    }
    char text[MAX_COLUMNS + 1];
    ksnprintf(text, sizeof text, "Pattern not found: %s", E.search);
    complain(text);
}

static void run_command(char *cmd)
{
    while (*cmd == ' ')
        ++cmd;
    char *arg = cmd;
    while (*arg && *arg != ' ')
        ++arg;
    if (*arg)
        *arg++ = 0;
    while (*arg == ' ')
        ++arg;

    if (!cmd[0])
        return;
    if (cmd[0] >= '0' && cmd[0] <= '9') {
        uint32_t line = 0;
        for (char *p = cmd; *p >= '0' && *p <= '9'; ++p)
            line = line * 10 + (uint32_t)(*p - '0');
        E.row = line ? (line <= E.count ? line - 1 : E.count - 1) : 0;
        E.col = first_nonblank(E.row);
        return;
    }
    if (!strcmp(cmd, "w")) {
        if (*arg)
            strlcopy(E.path, arg, sizeof E.path);
        save(E.path);
    } else if (!strcmp(cmd, "wq") || !strcmp(cmd, "x")) {
        if (*arg)
            strlcopy(E.path, arg, sizeof E.path);
        if ((!E.dirty && !strcmp(cmd, "x")) || save(E.path))
            E.quit = 1;
    } else if (!strcmp(cmd, "q")) {
        if (E.dirty)
            complain("No write since last change (add ! to override)");
        else
            E.quit = 1;
    } else if (!strcmp(cmd, "q!")) {
        E.quit = 1;
    } else if (!strcmp(cmd, "set")) {
        if (!strcmp(arg, "nu") || !strcmp(arg, "number"))
            E.numbers = 1;
        else if (!strcmp(arg, "nonu") || !strcmp(arg, "nonumber"))
            E.numbers = 0;
        else
            complain("Unknown option (try :set nu or :set nonu)");
    } else {
        char text[MAX_COLUMNS + 1];
        ksnprintf(text, sizeof text, "Not an editor command: %s", cmd);
        complain(text);
    }
}

/* Typing after : or /. Enter runs it, Esc cancels. */
static void input_key(int key)
{
    enum mode was = E.mode;
    if (key == ESC) {
        E.mode = NORMAL;
        return;
    }
    if (key == '\n') {
        E.input[E.input_length] = 0;
        E.mode = NORMAL;
        if (was == COMMAND) {
            run_command(E.input);
        } else {
            if (E.input_length)
                strlcopy(E.search, E.input, sizeof E.search);
            search(1);
        }
        return;
    }
    if (key == '\b') {
        if (!E.input_length)
            E.mode = NORMAL;
        else
            --E.input_length;
        return;
    }
    if (key >= ' ' && key < 127 && E.input_length + 1 < INPUT_MAX)
        E.input[E.input_length++] = (char)key;
}

/* ---- normal mode ------------------------------------------------------ */

static uint32_t count;     /* numeric prefix being typed, 0 = none */
static int pending;        /* operator waiting for its second key */
static uint32_t pending_count;

static void normal_key(int key)
{
    uint32_t n = count ? count : 1;
    int had_count = count != 0;

    if (pending) {
        int op = pending;
        uint32_t total = pending_count * (count ? count : 1);
        pending = 0;
        count = 0;
        if (key >= '1' && key <= '9' && op != 'r') { /* d3w style counts */
            pending = op;
            pending_count = total;
            count = (uint32_t)(key - '0');
            return;
        }
        switch (op) {
        case 'd':
            if (key == 'd') delete_line_range(total);
            else if (key == 'w') delete_words(total);
            else if (key == '$') delete_to_end();
            break;
        case 'y':
            if (key == 'y') {
                yank_lines(E.row, total);
                if (total > 2) {
                    char text[40];
                    ksnprintf(text, sizeof text, "%u lines yanked", total);
                    say(text);
                }
            }
            break;
        case 'g':
            if (key == 'g') { /* gg: first line, or line N with a count */
                E.row = pending_count ? (pending_count <= E.count ? pending_count - 1 : E.count - 1) : 0;
                E.col = first_nonblank(E.row);
            }
            break;
        case 'Z':
            if (key == 'Z') {
                if (!E.dirty || save(E.path))
                    E.quit = 1;
            }
            break;
        case 'r':
            if (key >= ' ' && key < 127 && E.col < current()->length) {
                save_undo();
                current()->text[E.col] = (char)key;
                E.dirty = 1;
            }
            break;
        }
        return;
    }

    if ((key >= '1' && key <= '9') || (key == '0' && count)) {
        count = count * 10 + (uint32_t)(key - '0');
        if (count > 100000)
            count = 100000;
        return;
    }
    count = 0;
    E.message[0] = 0;

    switch (key) {
    case 'h': case KEY_LEFT: case '\b':
        E.col = E.col > n ? E.col - n : 0;
        break;
    case 'l': case KEY_RIGHT: case ' ':
        E.col += n;
        break;
    case 'j': case KEY_DOWN: case '\n':
        E.row = E.row + n < E.count ? E.row + n : E.count - 1;
        E.col = key == '\n' ? first_nonblank(E.row) : E.want_col;
        break;
    case 'k': case KEY_UP:
        E.row = E.row > n ? E.row - n : 0;
        E.col = E.want_col;
        break;
    case KEY_PAGE_DOWN: case 6: /* Ctrl+F */
        E.row = E.row + E.text_rows * n < E.count ? E.row + E.text_rows * n : E.count - 1;
        E.top = E.row;
        break;
    case KEY_PAGE_UP: case 2: /* Ctrl+B */
        E.row = E.row > E.text_rows * n ? E.row - E.text_rows * n : 0;
        break;
    case '0': case KEY_HOME: E.col = 0; break;
    case '^': E.col = first_nonblank(E.row); break;
    case '$': case KEY_END: E.col = current()->length; break;
    case 'w': for (uint32_t i = 0; i < n; ++i) word_forward(); break;
    case 'b': for (uint32_t i = 0; i < n; ++i) word_back(); break;
    case 'G': /* last line, or line N with a count */
        E.row = had_count ? (n <= E.count ? n - 1 : E.count - 1) : E.count - 1;
        E.col = first_nonblank(E.row);
        break;
    case 'i': save_undo(); E.mode = INSERT; break;
    case 'a': save_undo(); E.mode = INSERT; if (current()->length) ++E.col; break;
    case 'I': save_undo(); E.mode = INSERT; E.col = first_nonblank(E.row); break;
    case 'A': save_undo(); E.mode = INSERT; E.col = current()->length; break;
    case 'o': open_line(0); break;
    case 'O': open_line(1); break;
    case 'x': case KEY_DELETE: delete_chars(n, 0); break;
    case 'X': delete_chars(n, 1); break;
    case 'D': delete_to_end(); break;
    case 'J': join_lines(n + 1); break;
    case 'p': for (uint32_t i = 0; i < n; ++i) put(0); break;
    case 'P': for (uint32_t i = 0; i < n; ++i) put(1); break;
    case 'u': for (uint32_t i = 0; i < n; ++i) undo(); break;
    case 'n': search(1); break;
    case 'N': search(0); break;
    case 'd': case 'y': case 'g': case 'Z': case 'r':
        pending = key;
        pending_count = key == 'g' && !had_count ? 0 : n;
        return;
    case ':': case '/':
        E.mode = key == ':' ? COMMAND : SEARCH;
        E.input_length = 0;
        return;
    case 7: { /* Ctrl+G: file info */
        char text[MAX_COLUMNS + 1];
        ksnprintf(text, sizeof text, "\"%s\"%s %u lines", E.path[0] ? E.path : "[No Name]",
                  E.dirty ? " [Modified]" : "", E.count);
        say(text);
        break;
    }
    default:
        break;
    }

    /* Horizontal moves set the column that j and k try to keep. */
    clamp();
    if (key != 'j' && key != 'k' && key != KEY_UP && key != KEY_DOWN)
        E.want_col = E.col;
}

/* ---- screen ----------------------------------------------------------- */

static void measure(void)
{
    unsigned columns, rows;
    console_size(&columns, &rows);
    E.cols = columns;
    E.text_rows = rows - 1;
}

static void draw(void)
{
    measure(); /* the terminal may have been resized */
    clamp();
    uint32_t gutter = E.numbers ? 5 : 0;
    uint32_t width = E.cols - gutter;

    if (E.row < E.top)
        E.top = E.row;
    if (E.row >= E.top + E.text_rows)
        E.top = E.row - E.text_rows + 1;
    if (E.col < E.left)
        E.left = E.col;
    if (E.col >= E.left + width)
        E.left = E.col - width + 1;

    char text[MAX_COLUMNS + 1];
    for (uint32_t r = 0; r < E.text_rows; ++r) {
        uint32_t index = E.top + r;
        uint32_t at = 0;
        if (index < E.count) {
            if (gutter) {
                ksnprintf(text, sizeof text, "%4u ", index + 1);
                console_put(r, 0, text, NUMBER_COLOR);
            }
            struct line *l = &E.lines[index];
            for (uint32_t c = E.left; c < l->length && at < width; ++c) {
                char ch = l->text[c];
                text[at++] = (ch >= ' ' && ch < 127) ? ch : '?';
            }
            while (at < width)
                text[at++] = ' ';
            text[at] = 0;
            console_put(r, gutter, text, TEXT_COLOR);
        } else {
            text[at++] = '~';
            while (at < E.cols)
                text[at++] = ' ';
            text[at] = 0;
            console_put(r, 0, text, TILDE_COLOR);
        }
    }

    /* Bottom line: : or / input, else a message or the mode, plus position. */
    if (E.mode == COMMAND || E.mode == SEARCH) {
        uint32_t at = 0;
        text[at++] = E.mode == COMMAND ? ':' : '/';
        for (uint32_t i = 0; i < E.input_length && at < E.cols; ++i)
            text[at++] = E.input[i];
        while (at < E.cols)
            text[at++] = ' ';
        text[at] = 0;
        console_put(E.text_rows, 0, text, STATUS_COLOR);
        console_place_cursor(E.text_rows, 1 + E.input_length);
        return;
    }

    char right[40];
    ksnprintf(right, sizeof right, "%s%s  %u,%u", E.path[0] ? "" : "[No Name]",
              E.dirty ? " [+]" : "", E.row + 1, E.col + 1);
    char name[MAX_COLUMNS + 1];
    strlcopy(name, E.path, sizeof name);
    for (uint32_t i = 0; i < E.cols; ++i)
        text[i] = ' ';
    text[E.cols] = 0;
    console_put(E.text_rows, 0, text, STATUS_COLOR);

    if (E.message[0])
        console_put(E.text_rows, 0, E.message, E.message_is_error ? ERROR_COLOR : STATUS_COLOR);
    else if (E.mode == INSERT)
        console_put(E.text_rows, 0, "-- INSERT --", MODE_COLOR);

    char status[MAX_COLUMNS + 1];
    ksnprintf(status, sizeof status, "%s%s", name, right);
    uint32_t length = (uint32_t)strlen(status);
    uint32_t start = length < 40 ? E.cols - 1 - length : 40;
    console_put(E.text_rows, start, status, STATUS_COLOR);

    console_place_cursor((E.row - E.top), gutter + (E.col - E.left));
}

/* ---- entry point ------------------------------------------------------ */

static void edit(struct fs_node *cwd, const char *path);

/* The editor's state is one global, so one vi at a time across terminals. */
void vi_edit(struct fs_node *cwd, const char *path)
{
    static int open;
    if (open) {
        kprintf("vi: already open in another terminal\n");
        return;
    }
    open = 1;
    edit(cwd, path);
    open = 0;
}

static void edit(struct fs_node *cwd, const char *path)
{
    memset(&E, 0, sizeof E);
    count = 0;
    pending = 0;
    E.cwd = cwd;

    if (path) {
        strlcopy(E.path, path, sizeof E.path);
        struct fs_node *file = fs_lookup(cwd, path);
        if (file && file->is_dir) {
            kprintf("vi: %s: is a folder\n", path);
            return;
        }
        if (file) {
            load_text(file->data, file->size);
            char text[MAX_COLUMNS + 1];
            ksnprintf(text, sizeof text, "\"%s\" %uL, %uB", path, E.count, file->size);
            say(text);
        } else {
            load_text("", 0);
            char text[MAX_COLUMNS + 1];
            ksnprintf(text, sizeof text, "\"%s\" [New File]", path);
            say(text);
        }
    } else {
        load_text("", 0);
        say("Type :q to quit, i to insert text, :w name to save");
    }

    while (!E.quit) {
        draw();
        int key = keyboard_getkey();
        if (E.mode == INSERT) {
            insert_key(key);
            E.message[0] = 0;
            clamp();
            E.want_col = E.col;
        } else if (E.mode == COMMAND || E.mode == SEARCH) {
            input_key(key);
        } else {
            normal_key(key);
        }
    }

    free_buffer();
    kfree(E.reg);
    for (uint32_t i = 0; i < E.undo_count; ++i)
        kfree(E.undo[i].data);
    console_clear();
}
