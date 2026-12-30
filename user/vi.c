/* vi [file]: edit a text file, like the classic vi: operators and motions, visual mode, :s and :g, registers, marks, macros, undo and redo.

   On the desktop it opens a window of its own; in text mode (or with no
   free tile) it draws in its terminal. The text lives in one flat buffer
   that always ends with a newline. Undo works by comparing the text with
   a copy taken after the last change and storing only the part that
   differs. Commands read keys one at a time through key(), which also
   replays keys for `.` and macros.

   Places in the text are byte offsets. Functions that may not find one
   return -1. */
#include "sys.h"

typedef uint8_t byte;

enum {
    MAX_FILE = 256 * 1024, TEXT_CAP = 384 * 1024, UNDO_CAP = 400 * 1024, REG_CAP = 288 * 1024,
    MAX_COLS = 128, MAX_ROWS = 64,
    HISTORY = 16, LINE = 128, MESSAGE = 161,
    NONE = 0x7FFFFFFF, /* no place, or past every place */
};

enum { ENTER = 10, BACKSPACE = 8, ESC = 27, CLICK = 0x200, DRAG, PASTE, NO_KEY };
#define CTRL(c) ((c) & 0x1F)

/* Colours: background * 16 + foreground. */
enum {
    A_TEXT = 0x07, A_TILDE = 0x09, A_NUMBER = 0x08, A_MODE = 0x0E, A_ERROR = 0x4F, A_VISUAL = 0x1F,
    A_FOUND = 0x60, A_CURSOR = 0x70, A_INSERT = 0xE0,
};
/* The desktop's 16 colours, so a vi window matches the terminals. */
static const uint32_t palette[16] = {
    0x0C0E12, 0x2B4F81, 0x4E9A06, 0x06989A, 0xCC3333, 0x8E5BA8, 0xC4A000, 0xC8CCD0,
    0x5C6370, 0x6FA8F5, 0x8AE234, 0x34E2E2, 0xFF6B6B, 0xD49BE8, 0xFCE94F, 0xF5F7FA,
};

static const char help[] =
    "vi keys (Esc goes back to normal mode)\n"
    " move     h j k l  w b e ge  0 ^ $  gg G  f t F T ; ,  % { }  H M L\n"
    "          Ctrl+D Ctrl+U Ctrl+F Ctrl+B Ctrl+E Ctrl+Y  zz zt zb\n"
    " insert   i a I A o O  R replace  Ctrl+W Ctrl+U Ctrl+R x (register)\n"
    " edit     x X r J gJ ~ .  u undo  Ctrl+R redo  Ctrl+A Ctrl+X numbers\n"
    " change   d c y < > g~ gu gU, then a motion, a text object or the\n"
    "          same key again (dd cc yy >>). D C S s Y. Objects: iw aw iW\n"
    "          aW i\" a\" i' a' i( a( i{ a{ i[ a[ i< a< ip ap\n"
    " paste    p P  \"a to \"z name registers (\"A appends), \"_ discards\n"
    "          \"+p or Alt+V pastes what another tile copied\n"
    " macros   qa ... q records into a, @a plays it, @@ again, @: last :\n"
    " visual   v V Ctrl+V, then d c y < > ~ u U r J p I A : o gv\n"
    " search   / ? n N * #  (. * \\+ \\= ^ $ [a-z] \\< \\> \\s \\d \\w)  :noh\n"
    " marks    ma 'a `a '' and '< '> for the last visual selection\n"
    " files    :w :w name :q :q! :wq :x ZZ ZQ :e name :e! :r name :sav name\n"
    " lines    :N  :s/old/new/g  :%s///gi  :g/pat/d  :v/pat/d  :g/pat/s///\n"
    "          :d :y :m N :t N :j :> :< :pu x :k a  (ranges: 1,5 . $ % 'a,'b)\n"
    " options  :set nu wrap ic hls ai et ts=4 (no... turns off)  :reg :marks";

/* How a range of text ends: before its last character, after it, or whole
   lines. BLOCK is a rectangle, only for registers. */
enum { EXCLUSIVE, INCLUSIVE, LINES, BLOCK };

/* The text, and the copy that undo compares it with. */
static byte t[TEXT_CAP], shadow[TEXT_CAP];
static int n, shadow_n;
static int lowest = NONE; /* the lowest place changed since the copy */
static int changed;       /* since the copy */
static int did;           /* the command changed something: `.` repeats it */

static byte undo_store[UNDO_CAP];
static int undo_top, redo_top = UNDO_CAP, depth, saved_depth;

/* Registers: 0 is "", 1-26 are "a to "z, 27 is "0, 28 is for :move. */
enum { REG_YANK = 27, REG_HIDDEN, REG_CLIP /* "+ */, REGS };
static byte reg_store[REG_CAP];
static int reg_used, reg_start, reg_full, unnamed;
static struct reg {
    int at, length, kind;
} regs[REGS];

static uint16_t screen[MAX_ROWS * MAX_COLS], shown[MAX_ROWS * MAX_COLS];
static int map[MAX_ROWS * MAX_COLS]; /* the place each cell shows, or -1 */

static byte feed[4096], record[2048], last_change[2048], macro[4096];
static int feed_n, record_n, last_n, macro_n;
static int recording, record_bad; /* the keys of this command, for `.` */
static int macro_reg, last_macro;
static const char *more; /* a page of text to show until a key is pressed */
static char page[2048];

static char history[HISTORY][LINE], command[LINE], last_ex[LINE];
static int history_n, command_n;

static int cur, want, top, left, visual_start, insert_end;
static int rows, cols, gutter, text_cols = 1, window_w, window_h;
static char path[LINE], message[MESSAGE], pattern[MESSAGE], last_sub[LINE];
static int message_error, search_back, highlight;
static int number, wrap = 1, tabs = 4, ignore_case, show_matches = 1, auto_indent = 1, expand_tabs = 1;

enum { MARK_VISUAL_START = 26, MARK_VISUAL_END, MARK_JUMP, MARKS };
static int marks[MARKS];
/* n normal, i insert, R replace, v V and Ctrl+V visual, : / ? a prompt */
static int mode = 'n';
static int last_visual_mode, last_visual_start, last_visual_cur;
static int find_kind, find_char_key; /* the last f t F T */
static int vertical;                 /* the motion keeps the wanted column */
static int in_window, redraw = 1, cursor_row = -1, cursor_col;
static int mouse_at, press_at, quit;

static void error(const char *text);
static int key(void);
static int prompt(int kind);
static void ex(const char *c);
static void insert_mode(int count, int kind);
static int save(const char *name, int a, int b, int whole);

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }
static int is_lower(int c) { return c >= 'a' && c <= 'z'; }
static int is_alpha(int c) { return is_lower(lower(c)); }
static int upper(int c) { return is_lower(c) ? c - 32 : c; }
static int is_word(int c) { return is_alpha(c) || is_digit(c) || c == '_' || c >= 0x80; }
static int is_blank(int c) { return c == ' ' || c == '\t'; }

/* 0 for space, then two kinds of characters that make up words. */
static int class(int c, int big)
{
    return is_blank(c) || c == '\n' ? 0 : big || is_word(c) ? 1 : 2;
}

static void append_num(char *to, int value)
{
    char space[12];
    append(to, MESSAGE, num_text(value, space));
}

static void set_line(char to[LINE], const char *from)
{
    to[0] = '\0';
    append(to, LINE, from);
}

/* ---- the text --------------------------------------------------------------- */

static int at(int p) { return p < n ? t[p] : '\n'; }

static int line_start(int p)
{
    p = min(p, n - 1);
    while (p > 0 && t[p - 1] != '\n')
        p--;
    return p;
}

static int line_end(int p)
{
    p = min(p, n - 1);
    while (t[p] != '\n')
        p++;
    return p;
}

static int next_line(int p)
{
    int e = line_end(p);
    return e + 1 < n ? e + 1 : -1;
}

static int previous_line(int p)
{
    int s = line_start(p);
    return s ? line_start(s - 1) : -1;
}

static int count_lines(int a, int b)
{
    int count = 0;
    for (; a < b; a++)
        count += t[a] == '\n';
    return count;
}

static int line_number(int p) { return 1 + count_lines(0, min(p, n)); }
static int total_lines(void) { return line_number(n - 1); }

static int line_at(int number_wanted)
{
    if (number_wanted <= 1)
        return 0;
    for (int i = 0, k = 1; i < n - 1; i++) {
        if (t[i] == '\n' && ++k == number_wanted)
            return i + 1;
    }
    return line_start(n - 1);
}

static int first_nonblank(int p)
{
    while (is_blank(at(p)))
        p++;
    return p;
}

/* Width on screen of character c at display column x. */
static int char_width(int c, int x) { return c == '\t' ? tabs - x % tabs : 1; }

static int column(int p)
{
    int x = 0;
    for (int q = line_start(p); q < p; q++)
        x += char_width(t[q], x);
    return x;
}

/* The character of the line at `s` that covers display column `col`. */
static int at_column(int s, int col, int end_ok)
{
    int e = line_end(s), x = 0, p = s;
    while (p < e) {
        int w = char_width(t[p], x);
        if (x + w > col)
            break;
        x += w;
        p++;
    }
    return p == e && !end_ok && p > s ? p - 1 : p;
}

static void adjust_one(int *m, int where, int removed, int added)
{
    if (*m != NONE && *m >= where)
        *m = *m < where + removed ? where : *m - removed + added;
}

/* Keeps remembered places on their text when it moves. */
static void adjust(int where, int removed, int added)
{
    for (int i = 0; i < MARKS; i++)
        adjust_one(&marks[i], where, removed, added);
    adjust_one(&top, where, removed, added);
    adjust_one(&visual_start, where, removed, added);
    adjust_one(&last_visual_start, where, removed, added);
    adjust_one(&last_visual_cur, where, removed, added);
}

static void touch(int p)
{
    changed = did = 1;
    lowest = min(lowest, p);
}

/* Opens a gap of `length` bytes. */
static int make_gap(int where, int length)
{
    if (n + length > TEXT_CAP) {
        error("Not enough room: the text would be too big");
        return 0;
    }
    memmove(t + where + length, t + where, (size_t)(n - where));
    n += length;
    touch(where);
    adjust(where, 0, length);
    return 1;
}

static int insert(int where, const void *text, int length)
{
    if (!length)
        return 1;
    if (!make_gap(where, length))
        return 0;
    memcpy(t + where, text, (size_t)length);
    return 1;
}

static int insert_spaces(int where, int count)
{
    if (count <= 0)
        return 1;
    if (!make_gap(where, count))
        return 0;
    memset(t + where, ' ', (size_t)count);
    return 1;
}

/* Copies t[a..b) to `where`, which may be anywhere. */
static int duplicate(int a, int b, int where)
{
    int length = b - a;
    if (!length)
        return 1;
    if (!make_gap(where, length))
        return 0;
    if (a >= where) {
        memmove(t + where, t + a + length, (size_t)length);
    } else if (b <= where) {
        memmove(t + where, t + a, (size_t)length);
    } else {
        memmove(t + where, t + a, (size_t)(where - a));
        memmove(t + where + (where - a), t + where + length, (size_t)(b - where));
    }
    return 1;
}

static void delete(int a, int b)
{
    b = min(b, n);
    if (a >= b)
        return;
    memmove(t + a, t + b, (size_t)(n - b));
    n -= b - a;
    touch(a);
    adjust(a, b - a, 0);
    if (!n || t[n - 1] != '\n')
        t[n++] = '\n';
}

static void set(int p, int c)
{
    if (t[p] != c) {
        t[p] = (byte)c;
        touch(p);
    }
}

/* Where display column `col` starts on the line at `s`. A line too short is
   filled out with spaces if `pad`, else the answer is -1. */
static int column_place(int s, int col, int pad)
{
    int e = line_end(s), x = 0, p = s;
    for (; p < e && x < col; p++)
        x += char_width(t[p], x);
    if (x < col) {
        if (!pad || !insert_spaces(p, col - x))
            return -1;
        p += col - x;
    }
    return p;
}

/* In normal mode the cursor is on a character, not after the last one. */
static void fix_cursor(void)
{
    cur = min(cur, n - 1);
    if (t[cur] == '\n' && cur > line_start(cur))
        cur--;
}

static void set_want(void) { want = column(cur); }
static int dirty(void) { return changed || depth != saved_depth; }

/* ---- undo and redo ------------------------------------------------------------
   One store holds two stacks: undo steps grow up from the bottom, redo steps
   down from the top. A step is [at][length][saved length][saved bytes][total]:
   put the saved bytes in place of `length` bytes at `at`. Applying a step
   pushes its opposite onto the other stack, so each step stores only one side
   of a change. */

static int load_int(int i)
{
    int value;
    memcpy(&value, undo_store + i, 4);
    return value;
}

static void store_int(int i, int value) { memcpy(undo_store + i, &value, 4); }

/* Drops the oldest undo steps until `need` bytes are free, keeping the newest
   `keep` bytes of the undo stack. */
static int make_room(int need, int keep)
{
    while (redo_top - undo_top < need) {
        if (!undo_top)
            return 0;
        int first = 16 + load_int(8);
        if (undo_top - first < keep)
            return 0;
        memmove(undo_store, undo_store + first, (size_t)(undo_top - first));
        undo_top -= first;
    }
    return 1;
}

static void push_step(int redo, int where, int length, const byte *saved, int saved_n, int keep)
{
    int total = 16 + saved_n;
    if (!make_room(total, keep)) {
        if (redo)
            redo_top = UNDO_CAP;
        else
            undo_top = 0;
        return;
    }
    int s = redo ? redo_top - total : undo_top;
    store_int(s, where);
    store_int(s + 4, length);
    store_int(s + 8, saved_n);
    memcpy(undo_store + s + 12, saved, (size_t)saved_n);
    store_int(s + 12 + saved_n, total);
    if (redo)
        redo_top = s;
    else
        undo_top += total;
}

static void update_shadow(int from)
{
    memcpy(shadow + from, t + from, (size_t)(n - from));
    shadow_n = n;
    changed = 0;
    lowest = NONE;
}

/* Stores what changed since the last call as one undo step. */
static void commit(void)
{
    if (!changed)
        return;
    int p = min(lowest, min(shadow_n, n)), same = 0;
    while (p < shadow_n && p < n && shadow[p] == t[p])
        p++;
    while (same < shadow_n - p && same < n - p && shadow[shadow_n - 1 - same] == t[n - 1 - same])
        same++;
    int old_length = shadow_n - p - same, new_length = n - p - same;
    if (old_length + new_length > 0) {
        redo_top = UNDO_CAP; /* a new change forgets the undone steps */
        if (saved_depth != NONE && saved_depth > depth)
            saved_depth = NONE;
        depth++;
        push_step(0, p, new_length, shadow + p, old_length, 0);
    }
    update_shadow(p);
}

static int undo(int redo)
{
    commit();
    if (redo ? redo_top == UNDO_CAP : !undo_top) {
        error(redo ? "Already at newest change" : "Already at oldest change");
        return 0;
    }
    int s = redo ? redo_top : undo_top - load_int(undo_top - 4);
    int p = load_int(s), length = load_int(s + 4), saved_n = load_int(s + 8), total = 16 + saved_n;
    if (n - length + saved_n > TEXT_CAP) {
        error("Not enough room to undo");
        return 0;
    }
    /* keep what is there now on the other stack, then put the step in */
    push_step(!redo, p, saved_n, t + p, length, redo ? 0 : total);
    if (!redo)
        s = undo_top - total; /* the undo stack may have moved down */
    memmove(t + p + saved_n, t + p + length, (size_t)(n - p - length));
    n += saved_n - length;
    memcpy(t + p, undo_store + s + 12, (size_t)saved_n);
    adjust(p, length, saved_n);
    if (redo) {
        redo_top = s + total;
        depth++;
    } else {
        undo_top = s;
        depth--;
    }
    update_shadow(p);
    cur = min(p, n - 1);
    return 1;
}

/* ---- registers -----------------------------------------------------------------
   All registers share one store. One being written is built at its end (from
   reg_start) and becomes the register in reg_finish. */

static int reg_index(int r)
{
    return r == '+' ? REG_CLIP : r == '"' ? 0 : r == '0' ? REG_YANK : is_alpha(r) ? lower(r) - 'a' + 1 : -1;
}

static void reg_cut(int where, int length)
{
    memmove(reg_store + where, reg_store + where + length, (size_t)(reg_used - where - length));
    reg_used -= length;
    for (int i = 0; i < REGS; i++) {
        if (regs[i].length && regs[i].at > where)
            regs[i].at -= length;
    }
}

static void reg_begin(int i, int appending)
{
    struct reg old = regs[i];
    reg_full = 0;
    reg_start = reg_used;
    if (!old.length)
        return;
    if (appending) {
        if (old.at + old.length != reg_used) {
            /* move it to the end, where it can grow */
            if (reg_used + old.length > REG_CAP) {
                reg_full = 1;
                return;
            }
            memcpy(reg_store + reg_used, reg_store + old.at, (size_t)old.length);
            reg_used += old.length;
            regs[i].length = 0;
            reg_cut(old.at, old.length);
        }
        reg_start = reg_used - old.length;
        return;
    }
    regs[i].length = 0;
    reg_cut(old.at, old.length);
    reg_start = reg_used;
}

static void reg_add(const void *text, int length)
{
    if (reg_used + length > REG_CAP) {
        reg_full = 1;
        return;
    }
    memcpy(reg_store + reg_used, text, (size_t)length);
    reg_used += length;
}

static void reg_finish(int i, int kind)
{
    if (reg_full) {
        reg_used = reg_start;
        regs[i].length = 0;
        error("Too much text to keep in a register");
        return;
    }
    regs[i].at = reg_start;
    regs[i].length = reg_used - reg_start;
    regs[i].kind = kind;
}

/* Starts writing the register a yank or delete goes to; -1 for "_. */
static int reg_target(int r, int yanking)
{
    if (r == '_')
        return -1;
    int i = is_alpha(r) || r == '+' ? reg_index(r) : yanking ? REG_YANK : 0;
    reg_begin(i, r >= 'A' && r <= 'Z');
    unnamed = i;
    return i;
}

static void yank(int r, int a, int b, int kind, int yanking)
{
    int i = reg_target(r, yanking);
    if (i >= 0) {
        reg_add(t + a, b - a);
        reg_finish(i, kind);
    }
    if (r == '+' || (yanking && !r))
        clipboard_set(t + a, (size_t)(b - a)); /* for the other tiles */
}

/* Fetches what was copied, here or in another tile, into "+. */
static void load_clipboard(void)
{
    reg_begin(REG_CLIP, 0);
    reg_used += clipboard_get(reg_store + reg_used, (size_t)(REG_CAP - reg_used));
    reg_finish(REG_CLIP, reg_used > reg_start && reg_store[reg_used - 1] == '\n' ? LINES : EXCLUSIVE);
}

/* The register named r, or 0 if it is empty. */
static const struct reg *reg_of(int r)
{
    if (r == '+')
        load_clipboard();
    int i = !r || r == '"' ? unnamed : reg_index(r);
    return i < 0 || !regs[i].length ? 0 : &regs[i];
}

static const byte *reg_text(const struct reg *r) { return reg_store + r->at; }

/* ---- messages and input ----------------------------------------------------------- */

static void say(const char *text)
{
    message[0] = '\0';
    append(message, MESSAGE, text);
    message_error = 0;
}

static void error(const char *text)
{
    say(text);
    message_error = 1;
    feed_n = 0; /* stop a macro or repeat that went wrong */
}

static void not_found(void)
{
    error("Pattern not found: ");
    append(message, MESSAGE, pattern);
}

/* Queues keys to be read before the keyboard: for `.` and macros. */
static int push_keys(const void *keys, int count)
{
    if (feed_n + count > (int)sizeof feed) {
        error("Too many keys to replay");
        return 0;
    }
    while (count)
        feed[feed_n++] = ((const byte *)keys)[--count];
    return 1;
}

static int push_text(const char *keys) { return push_keys(keys, (int)strlen(keys)); }

static void note_key(int k)
{
    if (!recording)
        return;
    if (k < 0x100 && record_n < (int)sizeof record)
        record[record_n++] = (byte)k;
    else
        record_bad = 1;
}

static void leave(void)
{
    if (in_window) {
        window_close();
    } else {
        screen_clear();
        raw_keys(0);
    }
}

/* Alt+Q on the window: save any changes (to /home/unsaved.txt if the text
   has no name yet), then stop. */
static void close_window(void)
{
    if (dirty()) {
        if (!path[0])
            set_line(path, "/home/unsaved.txt");
        if (save(path, 0, n, 1)) {
            print("vi: saved ");
            print(path);
            print("\n");
        }
    }
    leave();
    exit(0);
}

/* The place in the text under a mouse position in the window. */
static int place_under(int x, int y)
{
    if (x < 0 || y < 0 || y / 16 + 1 >= rows || x / 8 >= cols)
        return -1;
    return map[y / 16 * cols + x / 8];
}

static int read_input_key(void)
{
    struct event e;
    if (!in_window)
        return get_key();
    if (!window_event(&e, FOREVER))
        return NO_KEY;
    if (e.kind == EVENT_CLOSE)
        close_window();
    if (e.kind == EVENT_KEY)
        return e.key;
    if (e.kind == EVENT_PASTE || (e.kind == EVENT_MOUSE_DOWN && e.buttons & 2))
        return PASTE;
    if (e.kind == EVENT_MOUSE_UP && mode == 'v') {
        int a = min(visual_start, cur), b = max(visual_start, cur); /* selecting copies */
        clipboard_set(t + a, (size_t)(min(b + 1, n) - a));
    }
    if (e.kind == EVENT_REDRAW) {
        window_w = e.x;
        window_h = e.y;
        cols = min(max(window_w / 8, 0), MAX_COLS);
        rows = min(max(window_h / 16, 0), MAX_ROWS);
        redraw = 1;
    } else if (e.buttons & 1 && (e.kind == EVENT_MOUSE_DOWN || e.kind == EVENT_MOUSE_MOVE)) {
        int p = place_under(e.x, e.y);
        if (p >= 0 && e.kind == EVENT_MOUSE_DOWN) {
            mouse_at = press_at = p;
            return CLICK;
        }
        if (p >= 0 && p != mouse_at) {
            mouse_at = p;
            return DRAG;
        }
    }
    return NO_KEY;
}

/* ---- searching -------------------------------------------------------------------- */

/* How many bytes the regular-expression item at `p` takes. */
static int item_length(const char *p)
{
    if (*p == '\\' && p[1])
        return 2;
    if (*p == '[') {
        const char *q = p + 1;
        if (*q == '^')
            q++;
        if (*q == ']')
            q++;
        while (*q && *q != ']')
            q++;
        if (*q)
            return (int)(q + 1 - p);
    }
    return 1;
}

static int same(int a, int b) { return ignore_case ? lower(a) == lower(b) : a == b; }
static int between(int a, int c, int z) { return a <= c && c <= z; }

/* Does character c match the item at `p`? */
static int matches_item(const char *p, int c)
{
    int length = item_length(p);
    if (c == '\n')
        return 0;
    if (*p == '.')
        return 1;
    if (*p == '\\' && length == 2) {
        switch (p[1]) {
        case 's': return is_blank(c);
        case 'S': return !is_blank(c);
        case 'd': return is_digit(c);
        case 'D': return !is_digit(c);
        case 'w': return is_word(c);
        case 'W': return !is_word(c);
        case 'a': return is_alpha(c);
        case 'l': return is_lower(c);
        case 'u': return c >= 'A' && c <= 'Z';
        case 't': return c == '\t';
        default: return same((byte)p[1], c);
        }
    }
    if (*p == '[' && length > 1) {
        const char *end = p + length - 1, *q = p + 1;
        int negative = *q == '^', hit = 0;
        for (q += negative; q < end; q++) {
            if (q + 2 < end && q[1] == '-') {
                hit |= between((byte)q[0], c, (byte)q[2]) || (ignore_case && between(lower((byte)q[0]), lower(c), lower((byte)q[2])));
                q += 2;
            } else {
                hit |= same((byte)*q, c);
            }
        }
        return hit != negative;
    }
    return same((byte)*p, c);
}

/* Matches the rest of a pattern at place p. Returns the end of the match. */
static int match_here(const char *pat, int p)
{
    if (!*pat)
        return p;
    if (*pat == '$' && !pat[1])
        return at(p) == '\n' ? p : -1;
    if (*pat == '\\' && (pat[1] == '<' || pat[1] == '>')) {
        int before = p > 0 && is_word(t[p - 1]), here = p < n && is_word(t[p]);
        return (pat[1] == '<' ? here && !before : before && !here) ? match_here(pat + 2, p) : -1;
    }
    const char *rest = pat + item_length(pat);
    int least = 1, most = 1, k = 0;
    if (*rest == '*') {
        least = 0;
        most = NONE;
        rest++;
    } else if (*rest == '\\' && rest[1] == '+') {
        most = NONE;
        rest += 2;
    } else if (*rest == '\\' && (rest[1] == '=' || rest[1] == '?')) {
        least = 0;
        rest += 2;
    }
    while (k < most && p + k < n && matches_item(pat, t[p + k]))
        k++;
    for (; k >= least; k--) {
        int e = match_here(rest, p + k);
        if (e >= 0)
            return e;
    }
    return -1;
}

static int match_at(int p)
{
    if (pattern[0] == '^')
        return p && t[p - 1] != '\n' ? -1 : match_here(pattern + 1, p);
    return match_here(pattern, p);
}

/* The first match on the line that `p` is on, from p; its end in *end. */
static int match_in_line(int p, int *end)
{
    for (int e = line_end(p); p <= e; p++) {
        if ((*end = match_at(p)) >= 0)
            return p;
    }
    return -1;
}

/* The next match after (or before) `from`; adds to *wrapped if it went round. */
static int find(int from, int back, int *wrapped)
{
    for (int i = 1; i <= n; i++) {
        int p = back ? from - i : from + i, around = p < 0 || p >= n;
        if (around)
            p += back ? n : -n;
        if (match_at(p) >= 0) {
            *wrapped |= around;
            return p;
        }
    }
    return -1;
}

static int search(int back, int count)
{
    int p = cur, wrapped = 0;
    if (!pattern[0]) {
        error("No previous search pattern");
        return -1;
    }
    highlight = 1;
    while (count--) {
        p = find(p, back, &wrapped);
        if (p < 0) {
            not_found();
            return -1;
        }
    }
    if (wrapped)
        say(back ? "search hit TOP, continuing at BOTTOM" : "search hit BOTTOM, continuing at TOP");
    return p;
}

static void set_pattern(const char *text)
{
    pattern[0] = '\0';
    append(pattern, LINE, text);
    highlight = 1;
}

/* ---- the screen ---------------------------------------------------------------------- */

static void put(int row, int col, const char *text, int length, int attribute)
{
    for (int i = 0; i < length && col + i < cols; i++) {
        byte c = (byte)text[i];
        screen[row * cols + col + i] = (uint16_t)((c < 32 ? '?' : c) | attribute << 8);
    }
}

static void put_text(int row, int col, const char *text, int attribute)
{
    put(row, col, text, (int)strlen(text), attribute);
}

static int rows_of(int s)
{
    int w = wrap ? column(line_end(s)) : 0;
    return w ? (w + text_cols - 1) / text_cols : 1;
}

static int text_rows(void) { return max(rows - 1, 1); }

static void layout(void)
{
    if (!in_window) {
        int c, r;
        screen_size(&c, &r);
        c = min(c, MAX_COLS);
        r = min(r, MAX_ROWS);
        redraw |= c != cols || r != rows;
        cols = c;
        rows = r;
    }
    gutter = 0;
    if (number) {
        char space[12];
        gutter = max((int)strlen(num_text(total_lines(), space)), 3) + 1;
    }
    text_cols = cols > gutter + 1 ? cols - gutter : 1;
}

/* The line start `count` rows above the line at `line`. */
static int back_rows(int line, int count)
{
    int used = rows_of(line);
    while (line > 0) {
        int p = line_start(line - 1);
        used += rows_of(p);
        if (used > count + 1)
            break;
        line = p;
    }
    return line;
}

/* Moves the view so the cursor can be seen. */
static void scroll(void)
{
    int height = text_rows(), line = line_start(cur);
    top = line_start(min(top, n - 1));
    if (line < top) {
        int k = 0;
        for (int p = line; p < top && k <= height; k++)
            p = line_end(p) + 1;
        top = k > height ? back_rows(line, height / 2) : line;
    } else {
        int used = 0;
        for (int p = top; p < line && used <= 2 * height; p = line_end(p) + 1)
            used += rows_of(p);
        if (used > 2 * height) {
            top = back_rows(line, height / 2);
        } else {
            used += rows_of(line);
            while (used > height && top < line) {
                used -= rows_of(top);
                top = line_end(top) + 1;
            }
        }
    }
    int x = column(cur);
    if (wrap)
        left = 0;
    else if (x < left)
        left = x;
    else if (x >= left + text_cols)
        left = x + 1 - text_cols;
}

/* The display columns of a block selection. True if it runs to the ends of
   the lines ($). */
static int block_columns(int *first, int *last)
{
    int x1 = column(visual_start), x2 = column(cur);
    *first = min(x1, x2);
    *last = max(x1 + char_width(at(visual_start), x1), x2 + char_width(at(cur), x2)) - 1;
    return want == NONE;
}

static void draw_text_lines(void)
{
    int height = rows - 1, first = 0, last = 0, to_end = 0, found_end = 0;
    int a = min(visual_start, cur), b = max(visual_start, cur);
    int block = mode == CTRL('V'), visual = mode == 'v' || mode == 'V' || block;
    if (mode == 'V') {
        a = line_start(a);
        b = line_end(b);
    }
    if (block)
        to_end = block_columns(&first, &last);
    int show = show_matches && highlight && pattern[0];
    int line_no = line_number(top), p = top;
    for (int row = 0; row < height; line_no++) {
        if (p >= n) {
            put_text(row++, 0, "~", A_TILDE);
            continue;
        }
        int e = line_end(p), used = rows_of(p), x = 0;
        if (gutter) {
            char space[12];
            num_text(line_no, space);
            put_text(row, gutter - 1 - (int)strlen(space), space, A_NUMBER);
        }
        for (int q = p; q <= e; q++) {
            int c = q < e ? t[q] : ' ', w = q < e ? char_width(c, x) : 1, attribute = A_TEXT;
            if (show && q < e) {
                if (q >= found_end)
                    found_end = max(found_end, match_at(q));
                if (q < found_end)
                    attribute = A_FOUND;
            }
            if (visual && q >= a && q <= b && (!block || (q < e && x + w > first && (to_end || x <= last))))
                attribute = A_VISUAL;
            int glyph = c == '\t' ? ' ' : c < 32 ? '?' : c;
            for (int k = 0; k < w; k++) {
                int col = x + k - left, r = row, past = 0;
                if (col < 0)
                    continue;
                if (wrap) {
                    r += col / text_cols;
                    col %= text_cols;
                }
                /* the end of a line that exactly fills its rows */
                if (q == e && (wrap ? r >= row + used : col >= text_cols)) {
                    r = row + used - 1;
                    col = text_cols - 1;
                    past = 1;
                }
                if (col >= text_cols || r >= height)
                    continue;
                int i = r * cols + gutter + col;
                if (!past) {
                    screen[i] = (uint16_t)(glyph | attribute << 8);
                    map[i] = q;
                }
                if (q == cur && !k) {
                    cursor_row = r;
                    cursor_col = gutter + col;
                }
            }
            x += w;
        }
        /* clicks past the end of a line land on its end */
        for (int r = row; r < min(row + used, height); r++) {
            for (int col = gutter; col < cols; col++) {
                if (map[r * cols + col] < 0)
                    map[r * cols + col] = e;
            }
        }
        row += used;
        p = e + 1;
    }
}

static int wrapped_rows(int length) { return (max(length, 1) + cols - 1) / cols; }

static const char *text_line_end(const char *s)
{
    while (*s && *s != '\n')
        s++;
    return s;
}

/* Shows `more` at the bottom, its long lines wrapped. */
static void draw_more(void)
{
    int count = 0, room = rows - 1, row;
    for (const char *s = more, *e; s; s = *e ? e + 1 : 0) {
        e = text_line_end(s);
        count += wrapped_rows((int)(e - s));
    }
    row = room - count; /* below 0: the start doesn't fit */
    for (int i = max(row, 0) * cols; i < rows * cols; i++)
        screen[i] = ' ' | A_TEXT << 8;
    for (const char *s = more, *e; s; s = *e ? e + 1 : 0) {
        e = text_line_end(s);
        int length = (int)(e - s);
        for (int i = 0; i < wrapped_rows(length); i++, row++) {
            if (row >= 0)
                put(row, 0, s + i * cols, min(length - i * cols, cols), A_TEXT);
        }
    }
    put_text(room, 0, "Press any key to continue", A_MODE);
    cursor_row = room;
    cursor_col = min(25, cols - 1);
}

static void draw_status(void)
{
    int r = rows - 1, used;
    char text[MESSAGE] = "";
    if (mode == ':' || mode == '/' || mode == '?') {
        int skip = max(command_n + 2 - cols, 0);
        text[0] = (char)mode;
        put(r, 0, text, 1, A_TEXT);
        put(r, 1, command + skip, command_n - skip, A_TEXT);
        cursor_row = r;
        cursor_col = min(1 + command_n - skip, cols - 1);
        return;
    }
    if (message[0]) {
        put_text(r, 0, message, message_error ? A_ERROR : A_TEXT);
        used = (int)strlen(message);
    } else {
        append(text, MESSAGE, mode == 'i' ? "-- INSERT --" : mode == 'R' ? "-- REPLACE --" : mode == 'v' ? "-- VISUAL --"
                            : mode == 'V' ? "-- VISUAL LINE --" : mode == CTRL('V') ? "-- VISUAL BLOCK --" : "");
        if (macro_reg) {
            char name[2] = { (char)macro_reg, '\0' };
            append(text, MESSAGE, text[0] ? " recording @" : "recording @");
            append(text, MESSAGE, name);
        }
        put_text(r, 0, text, A_MODE);
        used = (int)strlen(text);
    }
    if (cols < 40 || used + 20 > cols)
        return;
    /* keys typed so far, then line,column and where in the file */
    if (recording && mode == 'n') {
        char keys[24];
        int k = 0;
        for (int i = max(record_n - 10, 0); i < record_n; i++) {
            if (record[i] < 32)
                keys[k++] = '^';
            keys[k++] = (char)(record[i] < 32 ? record[i] + 64 : record[i]);
        }
        put(r, cols - 30, keys, min(k, 10), A_TEXT);
    }
    int s = line_start(cur), x = column(cur), first = line_number(top), bottom = top;
    text[0] = '\0';
    append_num(text, line_number(cur));
    append(text, MESSAGE, ",");
    append_num(text, cur - s + 1);
    if (x != cur - s) {
        append(text, MESSAGE, "-");
        append_num(text, x + 1);
    }
    put_text(r, cols - 18, text, A_TEXT);
    for (int k = 0; bottom < n && k < rows - 1; bottom = line_end(bottom) + 1)
        k += rows_of(bottom);
    text[0] = '\0';
    if (first == 1 || bottom >= n) {
        append(text, MESSAGE, first > 1 ? "Bot" : bottom >= n ? "All" : "Top");
    } else {
        append_num(text, first * 100 / total_lines());
        append(text, MESSAGE, "%");
    }
    put_text(r, cols - 4, text, A_TEXT);
}

/* Sends the cells that changed to the window or the terminal. */
static void send_screen(void)
{
    if (redraw) {
        memset(shown, 0xFF, sizeof shown);
        if (in_window)
            draw_fill(0, 0, window_w, window_h, palette[0]);
        redraw = 0;
    }
    for (int row = 0; row < rows; row++) {
        uint16_t *now = screen + row * cols, *old = shown + row * cols;
        int a = 0, b = cols;
        while (a < cols && now[a] == old[a])
            a++;
        if (a == cols)
            continue;
        while (now[b - 1] == old[b - 1])
            b--;
        if (!in_window)
            screen_put(row, a, now + a, b - a);
        for (int s = a, e; in_window && s < b; s = e) {
            char text[MAX_COLS];
            int attribute = now[s] >> 8;
            for (e = s; e < b && now[e] >> 8 == attribute; e++)
                text[e - s] = (char)now[e];
            draw_bytes(s * 8, row * 16, text, e - s, palette[attribute & 15], palette[attribute >> 4]);
        }
        memcpy(old, now, (size_t)cols * sizeof *now);
    }
    if (!in_window && cursor_row >= 0)
        screen_cursor(cursor_row, cursor_col);
}

static void render(void)
{
    layout();
    if (rows < 2 || cols < 8)
        return;
    scroll();
    for (int i = 0; i < rows * cols; i++) {
        screen[i] = ' ' | A_TEXT << 8;
        map[i] = -1;
    }
    cursor_row = -1;
    draw_text_lines();
    if (more)
        draw_more();
    else
        draw_status();
    if (in_window && cursor_row >= 0) {
        uint16_t *cell = &screen[cursor_row * cols + cursor_col];
        int block = mode == 'n' || mode == 'v' || mode == 'V' || mode == CTRL('V');
        *cell = (uint16_t)((*cell & 0xFF) | (block ? A_CURSOR : A_INSERT) << 8);
    }
    send_screen();
}

/* The next key: replayed keys first, then the keyboard (drawing the screen
   while it waits). */
static int key(void)
{
    int k;
    if (feed_n) {
        k = feed[--feed_n];
        note_key(k);
        return k;
    }
    for (;;) {
        render();
        k = read_input_key();
        if (k == NO_KEY)
            continue;
        if (!more)
            break;
        more = 0;
        redraw = 1;
    }
    if (macro_reg && k < 0x100 && macro_n < (int)sizeof macro)
        macro[macro_n++] = (byte)k;
    note_key(k);
    return k;
}

/* ---- motions --------------------------------------------------------------------------- */

static int word_forward(int p, int big)
{
    int c = class(at(p), big);
    while (c && p < n - 1 && class(at(p), big) == c)
        p++;
    while (p < n - 1 && !class(at(p), big)) {
        p++;
        if (t[p - 1] == '\n' && at(p) == '\n')
            break; /* an empty line counts as a word */
    }
    return p;
}

static int word_end(int p, int big)
{
    p++;
    while (p < n - 1 && !class(at(p), big))
        p++;
    int c = class(at(p), big);
    while (c && p + 1 < n - 1 && class(at(p + 1), big) == c)
        p++;
    return min(p, n - 1);
}

/* Back over blanks from p, but not past an empty line. True if on one. */
static int skip_blanks_back(int *p, int big)
{
    for (; *p > 0 && !class(t[*p], big); --*p) {
        if (t[*p] == '\n' && t[*p - 1] == '\n')
            return 1;
    }
    return 0;
}

static int word_back(int p, int big)
{
    if (!p)
        return 0;
    p--;
    if (skip_blanks_back(&p, big))
        return p;
    int c = class(t[p], big);
    while (p > 0 && class(t[p - 1], big) == c)
        p--;
    return p;
}

static int word_end_back(int p, int big)
{
    int c = class(at(p), big);
    while (c && p > 0 && class(t[p - 1], big) == c)
        p--;
    if (!p)
        return 0;
    p--;
    skip_blanks_back(&p, big);
    return p;
}

static int paragraph(int p, int forward)
{
    int seen_text = 0;
    for (p = line_start(p); p >= 0; p = forward ? next_line(p) : previous_line(p)) {
        if (at(p) != '\n')
            seen_text = 1;
        else if (seen_text)
            return p;
    }
    return forward ? n - 1 : 0;
}

static int find_char(int k, int c, int count, int again, int *kind)
{
    int s = line_start(cur), e = line_end(cur), p = cur;
    int forward = k == 'f' || k == 't', step = forward ? 1 : -1;
    *kind = forward ? INCLUSIVE : EXCLUSIVE;
    /* ; after t would stay in front of the same character */
    if (again && lower(k) == 't' && p + step >= s && p + step < e && t[p + step] == c)
        p += step;
    while (count--) {
        do {
            p += step;
            if (p < s || p >= e)
                return -1;
        } while (t[p] != c);
    }
    return lower(k) == 't' ? p - step : p;
}

static int matching_bracket(void)
{
    static const char pairs[] = "()[]{}";
    int e = line_end(cur), p = cur, level = 0;
    while (p < e && !strchr(pairs, t[p] ? t[p] : ' '))
        p++;
    if (p >= e)
        return -1;
    int which = (int)(strchr(pairs, t[p]) - pairs), from = pairs[which], to = pairs[which ^ 1];
    for (int step = which & 1 ? -1 : 1; p >= 0 && p < n; p += step) {
        if (t[p] == from)
            level++;
        else if (t[p] == to && !--level)
            return p;
    }
    return -1;
}

/* `count` lines down from p (up if below 0), as far as they go; -1 if none. */
static int go_lines(int p, int count)
{
    int step = count < 0 ? -1 : 1;
    p = line_start(p);
    for (int i = 0; i != count; i += step) {
        int q = step > 0 ? next_line(p) : previous_line(p);
        if (q < 0)
            return i ? p : -1;
        p = q;
    }
    return p;
}

/* The same, but staying on p's line if there is nowhere to go. */
static int go_down(int p, int count)
{
    int q = go_lines(p, count);
    return q < 0 ? line_start(p) : q;
}

static int mark(int c)
{
    int i = is_lower(c) ? c - 'a' : c == '<' ? MARK_VISUAL_START : c == '>' ? MARK_VISUAL_END
          : c == '\'' || c == '`' ? MARK_JUMP : -1;
    return i < 0 || marks[i] >= n ? -1 : marks[i];
}

/* How many whole lines the view shows. */
static int visible_lines(void)
{
    int used = 0, count = 0;
    for (int p = top; p < n; p = line_end(p) + 1, count++) {
        used += rows_of(p);
        if (used > text_rows())
            break;
    }
    return max(count, 1);
}

/* * and #: search for the word under the cursor. */
static int search_word(int back, int whole, int count)
{
    int s = line_start(cur), e = line_end(cur), a = cur;
    char word[LINE] = "";
    while (a < e && !is_word(t[a]))
        a++;
    if (a >= e) {
        error("No word under the cursor");
        return -1;
    }
    while (a > s && is_word(t[a - 1]))
        a--;
    if (whole)
        append(word, LINE - 2, "\\<");
    int k = (int)strlen(word);
    for (int b = a; is_word(at(b)) && k < LINE - 3; b++)
        word[k++] = (char)t[b];
    word[k] = '\0';
    if (whole)
        append(word, LINE, "\\>");
    set_pattern(word);
    search_back = back;
    marks[MARK_JUMP] = cur;
    cur = a; /* so the word itself is skipped */
    int p = search(back, count);
    cur = marks[MARK_JUMP];
    return p;
}

static int motion_g(int c, int count, int has, int *kind)
{
    int p = cur;
    switch (c) {
    case 'g':
        marks[MARK_JUMP] = cur;
        *kind = LINES;
        return first_nonblank(has ? line_at(count) : 0);
    case 'e': case 'E':
        *kind = INCLUSIVE;
        while (count--)
            p = word_end_back(p, c == 'E');
        return p == cur ? -1 : p;
    case '_': {
        *kind = INCLUSIVE;
        int s = go_down(cur, count - 1);
        for (p = line_end(s); p > s && is_blank(t[p - 1]);)
            p--;
        return p > s ? p - 1 : s;
    }
    case '*': case '#':
        return search_word(c == '#', 0, count);
    }
    return -1;
}

/* Where a motion key goes from the cursor, or -1. `op` is the operator
   waiting for it, or 0; *kind says how a range to the place works. */
static int motion(int k, int g, int count, int has, int op, int *kind)
{
    int s = line_start(cur), e = line_end(cur), p = cur, big;
    count = max(count, 1);
    vertical = 0;
    *kind = EXCLUSIVE;
    if (g)
        return motion_g(k, count, has, kind);
    switch (k) {
    case 'h': case KEY_LEFT: case BACKSPACE:
        return cur == s ? -1 : max(cur - count, s);
    case 'l': case ' ': case KEY_RIGHT: {
        int limit = op ? e : max(e - 1, s);
        return cur >= limit ? -1 : min(cur + count, limit);
    }
    case '0': case KEY_HOME:
        return s;
    case '^':
        return first_nonblank(s);
    case '$': case KEY_END:
        p = count > 1 ? go_lines(cur, count - 1) : s;
        if (p < 0)
            return -1;
        e = line_end(p);
        if (e == p)
            return e;
        *kind = INCLUSIVE;
        return e - 1;
    case '|':
        return at_column(s, count - 1, 0);
    case 'j': case CTRL('N'): case KEY_DOWN: case 'k': case CTRL('P'): case KEY_UP:
        vertical = 1;
        *kind = LINES;
        p = go_lines(cur, k == 'j' || k == CTRL('N') || k == KEY_DOWN ? count : -count);
        return p < 0 ? -1 : at_column(p, want, 0);
    case '+': case ENTER: case 13: case '-':
        *kind = LINES;
        p = go_lines(cur, k == '-' ? -count : count);
        return p < 0 ? -1 : first_nonblank(p);
    case '_':
        *kind = LINES;
        return first_nonblank(go_down(cur, count - 1));
    case 'G':
        marks[MARK_JUMP] = cur;
        *kind = LINES;
        return first_nonblank(has ? line_at(count) : line_start(n - 1));
    case 'w': case 'W':
        big = k == 'W';
        if (op == 'c' && class(at(cur), big)) {
            /* cw on a word changes to its end, like ce */
            *kind = INCLUSIVE;
            for (int i = 0; i < count; i++) {
                if (i || class(at(p + 1), big) == class(at(p), big))
                    p = word_end(p, big);
            }
            return p;
        }
        while (count--)
            p = word_forward(p, big);
        if (op && p > e) {
            /* the last word of a line: stop at the end of that line */
            int start = line_start(p);
            if (first_nonblank(start) >= p && start > 0)
                p = start - 1;
        }
        return p == cur ? -1 : p;
    case 'e': case 'E':
        *kind = INCLUSIVE;
        while (count--)
            p = word_end(p, k == 'E');
        return p == cur ? -1 : p;
    case 'b': case 'B':
        while (count--)
            p = word_back(p, k == 'B');
        return p == cur ? -1 : p;
    case 'f': case 't': case 'F': case 'T': {
        int c = key();
        if (c == ESC || c == 3 || c >= 0x100)
            return -1;
        find_kind = k;
        find_char_key = c;
        return find_char(k, c, count, 0, kind);
    }
    case ';': case ',':
        if (!find_kind)
            return -1;
        return find_char(k == ';' ? find_kind : find_kind ^ 32, find_char_key, count, 1, kind); /* ^ 32: the other case */
    case '%':
        marks[MARK_JUMP] = cur;
        if (has) {
            *kind = LINES;
            return first_nonblank(line_at((min(count, 100) * total_lines() + 99) / 100));
        }
        *kind = INCLUSIVE;
        return matching_bracket();
    case '}': case '{':
        while (count--)
            p = paragraph(p, k == '}');
        marks[MARK_JUMP] = cur;
        return p;
    case 'H': case 'M': case 'L': {
        int last = visible_lines() - 1, from_edge = min(count - 1, last);
        marks[MARK_JUMP] = cur;
        *kind = LINES;
        return first_nonblank(go_down(top, k == 'H' ? from_edge : k == 'M' ? last / 2 : last - from_edge));
    }
    case 'n': case 'N':
        marks[MARK_JUMP] = cur;
        return search(search_back != (k == 'N'), count);
    case '*': case '#':
        return search_word(k == '#', 1, count);
    case '/': case '?':
        command_n = 0;
        if (!prompt(k))
            return -1;
        if (command_n)
            set_pattern(command);
        search_back = k == '?';
        marks[MARK_JUMP] = cur;
        return search(search_back, count);
    case '\'': case '`':
        p = mark(key());
        if (p < 0)
            return -1;
        marks[MARK_JUMP] = cur;
        if (k == '`')
            return p;
        *kind = LINES;
        return first_nonblank(line_start(p));
    }
    return -1;
}

/* ---- text objects ------------------------------------------------------------------------- */

static int bracket_object(int open, int close, int inner, int count, int *a, int *b)
{
    int p = cur, level = 0;
    if (at(p) == open)
        count--;
    if ((at(p) == open && count) || at(p) == close)
        p--;
    if (count) {
        for (; p >= 0; p--) {
            if (t[p] == close)
                level++;
            else if (t[p] == open && level)
                level--;
            else if (t[p] == open && !--count)
                break;
        }
        if (p < 0)
            return 0;
    }
    int z = p + 1;
    for (level = 0; z < n; z++) {
        if (t[z] == open)
            level++;
        else if (t[z] == close && !level--)
            break;
    }
    if (z >= n)
        return 0;
    *a = p;
    *b = z + 1;
    if (!inner)
        return 1;
    *a = p + 1;
    *b = z;
    if (at(*a) == '\n')
        ++*a; /* brackets on lines of their own stay where they are */
    int s = line_start(z);
    if (s > *a && first_nonblank(s) >= z)
        *b = s;
    *a = min(*a, *b);
    return 1;
}

static void word_object(int big, int inner, int count, int *a, int *b)
{
    int s = line_start(cur), e = line_end(cur);
    *a = *b = cur;
    for (int i = 0; i < count && *b < e; i++) {
        int c = class(t[*b], big);
        while (!i && *a > s && class(t[*a - 1], big) == c)
            --*a;
        while (*b < e && class(t[*b], big) == c)
            ++*b;
        if (inner)
            continue;
        if (c) {
            /* with the blanks after it, or if there are none, before it */
            int z = *b;
            while (*b < e && is_blank(t[*b]))
                ++*b;
            while (*b == z && !i && *a > s && is_blank(t[*a - 1]))
                --*a;
        } else {
            c = class(at(*b), big);
            while (*b < e && class(t[*b], big) == c)
                ++*b;
        }
    }
}

static int quote_object(int quote, int inner, int *a, int *b)
{
    int s = line_start(cur), e = line_end(cur), open = -1;
    for (int p = s; p < e; p++) {
        if (t[p] != quote || (p > s && t[p - 1] == '\\'))
            continue;
        if (open < 0) {
            open = p;
        } else if (p < cur) {
            open = -1;
        } else {
            *a = open + inner;
            *b = p + !inner;
            while (!inner && *b < e && is_blank(t[*b]))
                ++*b;
            return 1;
        }
    }
    return 0;
}

/* The object that i or a and then k name: [*a, *b), or the lines from *a to
   *b if *kind is LINES. 0 if there is none here. */
static int object(int which, int k, int count, int *a, int *b, int *kind)
{
    int inner = which == 'i';
    *kind = EXCLUSIVE;
    switch (k) {
    case 'w': case 'W':
        word_object(k == 'W', inner, count, a, b);
        return 1;
    case '"': case '\'': case '`':
        return quote_object(k, inner, a, b);
    case '(': case ')': case 'b':
        return bracket_object('(', ')', inner, count, a, b);
    case '{': case '}': case 'B':
        return bracket_object('{', '}', inner, count, a, b);
    case '[': case ']':
        return bracket_object('[', ']', inner, count, a, b);
    case '<': case '>':
        return bracket_object('<', '>', inner, count, a, b);
    case 'p': {
        int s = line_start(cur), empty = at(s) == '\n', q;
        *kind = LINES;
        *a = *b = s;
        while ((q = previous_line(*a)) >= 0 && (at(q) == '\n') == empty)
            *a = q;
        while ((q = next_line(*b)) >= 0 && (at(q) == '\n') == empty)
            *b = q;
        while (!inner && !empty && (q = next_line(*b)) >= 0 && at(q) == '\n')
            *b = q;
        return 1;
    }
    }
    return 0;
}

/* ---- changing text -------------------------------------------------------------------------- */

/* u lower case, U upper case, ~ the other case */
static int change_case(int op, int c)
{
    return op == 'u' ? lower(c) : op == 'U' || is_lower(c) ? upper(c) : lower(c);
}

static void say_count(int count, const char *what)
{
    char text[MESSAGE] = "";
    append_num(text, count);
    append(text, MESSAGE, what);
    say(text);
}

/* Moves the lines in [a, b) by `times` tab stops. */
static void shift(int a, int b, int right, int times)
{
    int amount = tabs * times;
    for (int s = a; s < b && s < n; s = line_end(s) + 1) {
        int e = line_end(s), before = n;
        if (e == s)
            continue;
        if (right && expand_tabs) {
            insert_spaces(s, amount);
        } else if (right) {
            for (int i = 0; i < times; i++)
                insert(s, "\t", 1);
        } else {
            int p = s, w = 0;
            for (; p < e && is_blank(t[p]) && w < amount; p++)
                w += char_width(t[p], w);
            delete(s, p);
        }
        b += n - before;
    }
}

/* Runs operator `op` on [a, b), or on the lines from a's to b's for LINES.
   `g` marks the case operators g~ gu gU; `times` is how far > and < go. */
static void apply(int op, int g, int r, int a, int b, int kind, int times)
{
    int whole = kind == LINES;
    a = whole ? line_start(a) : a;
    b = whole ? line_end(b) + 1 : min(b, n);
    if (a >= b) {
        if (op == 'c' && !g) { /* nothing to remove, as with ci" on "" */
            cur = a;
            insert_mode(1, 'i');
        }
        return;
    }
    int lines = count_lines(a, b);
    kind = whole ? LINES : EXCLUSIVE;
    if (g) {
        for (int p = a; p < b; p++)
            set(p, change_case(op, t[p]));
        cur = a;
    } else if (op == 'y') {
        yank(r, a, b, kind, 1);
        if (!whole || a < line_start(cur))
            cur = a;
        if (lines > 2)
            say_count(lines, " lines yanked");
    } else if (op == 'd') {
        yank(r, a, b, kind, 0);
        delete(a, b);
        cur = whole ? first_nonblank(line_start(a)) : a;
        if (lines > 2)
            say_count(lines, " fewer lines");
    } else if (op == 'c') {
        yank(r, a, b, kind, 0);
        if (whole) {
            a = auto_indent ? first_nonblank(a) : a;
            b--;
        }
        delete(a, b);
        cur = a;
        insert_mode(1, 'i');
        return;
    } else {
        shift(a, b, op == '>', times);
        cur = first_nonblank(line_start(a));
    }
    fix_cursor();
}

static int multiply(int a, int b)
{
    a = max(a, 1);
    b = max(b, 1);
    return a > 1000000 / b ? 1000000 : a * b;
}

/* Reads the digits of a count that starts with key *k; *k is then the key after it. */
static int read_count(int *k)
{
    int count = 0;
    while (is_digit(*k) && (*k != '0' || count)) {
        count = min(count * 10 + *k - '0', 999999);
        *k = key();
    }
    return count;
}

static void operator(int op, int g, int r, int count)
{
    int k = key(), a, b, kind, after_g = 0;
    int count2 = read_count(&k), has = count || count2;
    count = multiply(count, count2);
    if (k == 'g' && op != 'g') {
        k = key();
        after_g = !(g && k == op);
    }
    if (k == op && !after_g) {
        a = line_start(cur);
        apply(op, g, r, a, go_down(a, count - 1), LINES, 1);
        return;
    }
    if (!after_g && (k == 'i' || k == 'a')) {
        if (object(k, key(), count, &a, &b, &kind))
            apply(op, g, r, a, b, kind, 1);
        else
            feed_n = 0;
        return;
    }
    a = cur;
    b = motion(k, after_g, count, has, op, &kind);
    if (b < 0) {
        feed_n = 0;
        return;
    }
    apply(op, g, r, min(a, b), max(a, b) + (kind == INCLUSIVE), kind, 1);
}

static void open_line(int above)
{
    int s = line_start(cur), indent = auto_indent ? first_nonblank(s) - s : 0;
    int where = above ? s : line_end(cur) + 1;
    if (!insert(where, "\n", 1))
        return;
    s += above;
    duplicate(s, s + indent, where);
    cur = where + indent;
}

static void type_char(int c)
{
    byte b = (byte)c;
    if (mode == 'R' && at(cur) != '\n')
        set(cur, c);
    else if (!insert(cur, &b, 1))
        return;
    cur++;
}

/* Insert (or Replace) mode until Esc. A count repeats what was typed. */
static void insert_mode(int count, int kind)
{
    int start = cur, moved = 0, k;
    mode = kind;
    did = 1;
    while ((k = key()) != ESC && k != 3) {
        int s = line_start(cur), p = cur, x;
        const struct reg *r;
        switch (k) {
        case ENTER: case 13: {
            int indent = auto_indent ? min(first_nonblank(s) - s, cur - s) : 0;
            if (insert(cur, "\n", 1)) {
                duplicate(s, s + indent, cur + 1);
                cur += 1 + indent;
            }
            break;
        }
        case BACKSPACE:
            if (cur)
                delete(--cur, p);
            break;
        case KEY_DELETE:
            if (cur + 1 < n)
                delete(cur, cur + 1);
            break;
        case CTRL('W'): /* the word before the cursor */
            while (p > s && is_blank(t[p - 1]))
                p--;
            if (p > s) {
                int c = class(t[p - 1], 0);
                while (p > s && class(t[p - 1], 0) == c)
                    p--;
            }
            delete(p, cur);
            cur = p;
            break;
        case CTRL('U'):
            delete(s, cur);
            cur = s;
            break;
        case '\t':
            x = column(cur);
            x = tabs - x % tabs;
            if (!expand_tabs)
                type_char('\t');
            else if (insert_spaces(cur, x))
                cur += x;
            break;
        case CTRL('R'): /* then a name: insert that register */
            r = reg_of(key());
            if (r && insert(cur, reg_text(r), r->length))
                cur += r->length;
            break;
        case KEY_LEFT:
            moved = 1;
            cur -= cur > s;
            break;
        case KEY_RIGHT:
            moved = 1;
            cur += at(cur) != '\n';
            break;
        case KEY_UP: case KEY_DOWN:
            moved = 1;
            x = column(cur);
            p = go_lines(cur, k == KEY_UP ? -1 : 1);
            if (p >= 0)
                cur = at_column(p, x, 1);
            break;
        case KEY_HOME:
            moved = 1;
            cur = s;
            break;
        case KEY_END:
            moved = 1;
            cur = line_end(cur);
            break;
        case PASTE:
            r = reg_of('+');
            if (r && insert(cur, reg_text(r), r->length))
                cur += r->length;
            break;
        case CLICK:
            moved = 1;
            cur = mouse_at;
            break;
        default:
            if (k >= 32 && k < 127)
                type_char(k);
        }
        start = min(start, cur);
    }
    int length = cur - start;
    while (--count > 0 && !moved && length > 0 && duplicate(start, start + length, cur))
        cur += length;
    insert_end = cur;
    cur -= cur > line_start(cur);
    mode = 'n';
    fix_cursor();
    set_want();
}

static void paste_block(const byte *text, int length, int before, int count)
{
    int x = column(cur), first = -1, s = line_start(cur);
    if (!before && at(cur) != '\n')
        x += char_width(t[cur], x);
    for (const byte *end = text + length, *e; text <= end; text = e + 1) {
        for (e = text; e < end && *e != '\n';)
            e++;
        if (s < 0) {
            s = n;
            if (!insert(s, "\n", 1))
                break;
        }
        int p = column_place(s, x, 1);
        if (p < 0)
            break;
        for (int i = 0; i < count; i++)
            insert(p, text, (int)(e - text));
        if (first < 0)
            first = p;
        s = next_line(s);
    }
    if (first >= 0)
        cur = first;
}

static void paste(int name, int before, int count)
{
    const struct reg *r = reg_of(name);
    if (!r) {
        error("Nothing in that register");
        return;
    }
    const byte *text = reg_text(r);
    if (r->kind == LINES) {
        int where = before ? line_start(cur) : line_end(cur) + 1;
        while (count-- && insert(where, text, r->length))
            ;
        cur = first_nonblank(where);
    } else if (r->kind == BLOCK) {
        paste_block(text, r->length, before, count);
    } else {
        int where = before || at(cur) == '\n' ? cur : cur + 1, end = where, one_line = 1;
        while (count-- && insert(end, text, r->length))
            end += r->length;
        for (int i = 0; i < r->length; i++)
            one_line &= text[i] != '\n';
        cur = one_line ? max(end - 1, where) : where;
    }
    fix_cursor();
    set_want();
}

static void join(int count, int spaces)
{
    int done = 0;
    for (count = max(count, 2); count > 1; count--, done++) {
        int e = line_end(cur);
        if (e + 1 >= n)
            break;
        delete(e, spaces ? first_nonblank(e + 1) : e + 1);
        if (spaces && at(e) != '\n' && at(e) != ')' && e > line_start(e) && !is_blank(t[e - 1]))
            insert(e, " ", 1);
        cur = e;
    }
    if (!done)
        feed_n = 0;
    fix_cursor();
}

/* Adds to the number under or after the cursor. */
static void increment(int delta)
{
    int s = line_start(cur), e = line_end(cur), p = cur;
    while (p < e && !is_digit(t[p]))
        p++;
    if (p >= e) {
        feed_n = 0;
        return;
    }
    while (p > s && is_digit(t[p - 1]))
        p--;
    int negative = p > s && t[p - 1] == '-', z = p;
    long long value = 0;
    for (; z < e && is_digit(t[z]); z++) {
        if (value < 900000000000000000LL)
            value = value * 10 + (t[z] - '0');
    }
    value = (negative ? -value : value) + delta;

    /* Digits by subtracting powers of ten: a 64-bit division would need a
       library. */
    unsigned long long power[19], rest = (unsigned long long)(value < 0 ? -value : value);
    char digits[21];
    int count = 0;
    power[0] = 1;
    for (int i = 1; i < 19; i++)
        power[i] = power[i - 1] * 10;
    if (value < 0)
        digits[count++] = '-';
    for (int i = 18, started = 0; i >= 0; i--) {
        char d = '0';
        for (; rest >= power[i]; rest -= power[i])
            d++;
        started |= d > '0' || !i;
        if (started)
            digits[count++] = d;
    }
    delete(p - negative, z);
    insert(p - negative, digits, count);
    cur = p - negative + count - 1;
}

/* ---- visual mode ------------------------------------------------------------------------------- */

/* The part of the line at `s` in display columns first to last: [*a, *b). */
static void block_part(int s, int first, int last, int to_end, int *a, int *b)
{
    int e = line_end(s), x = 0, p = s;
    for (; p < e && x + char_width(t[p], x) <= first; p++)
        x += char_width(t[p], x);
    *a = p;
    for (; p < e && (to_end || x <= last); p++)
        x += char_width(t[p], x);
    *b = p;
}

/* Does something to the selected part of each line of a block: u U ~ change
   its case, r sets every character to c, y copies it to the register being
   written (if `copy`), d also deletes it. */
static void each_block_part(int op, int c, int copy)
{
    int first, last, to_end = block_columns(&first, &last);
    int a = min(visual_start, cur), b = max(visual_start, cur);
    int lines = line_number(b) - line_number(a), s = line_start(a);
    for (int i = 0; i <= lines && s >= 0; i++, s = next_line(s)) {
        block_part(s, first, last, to_end, &a, &b);
        if (op == 'y' || op == 'd') {
            if (copy && i)
                reg_add("\n", 1);
            if (copy)
                reg_add(t + a, b - a);
            if (op == 'd')
                delete(a, b);
        } else {
            for (; a < b; a++)
                set(a, op == 'r' ? c : change_case(op, t[a]));
        }
    }
}

/* Leaves visual mode, remembering the selection for gv and '< '>. */
static void end_visual(void)
{
    last_visual_mode = mode;
    last_visual_start = visual_start;
    last_visual_cur = cur;
    marks[MARK_VISUAL_START] = min(visual_start, cur);
    marks[MARK_VISUAL_END] = max(visual_start, cur);
    mode = 'n';
}

/* Insert on the first line of a block, then repeat the text on the others at
   the same column (I, A and c). With col NONE, at each line's end. */
static void block_insert(int first, int lines, int col, int pad)
{
    int p = col == NONE ? line_end(first) : column_place(first, col, pad);
    if (p < 0)
        return;
    cur = p;
    int before = total_lines();
    insert_mode(1, 'i');
    if (total_lines() != before || insert_end <= p)
        return;
    byte text[256];
    int length = min(insert_end - p, (int)sizeof text);
    memcpy(text, t + p, (size_t)length);
    for (int s = next_line(p); --lines > 0 && s >= 0; s = next_line(s)) {
        int where = col == NONE ? line_end(s) : column_place(s, col, pad);
        if (where >= 0)
            insert(where, text, length);
    }
    cur = p;
    fix_cursor();
}

static void block_operator(int op, int g, int r, int times)
{
    int first, last, b;
    int a = min(visual_start, cur), z = max(visual_start, cur), s = line_start(a);
    int lines = line_number(z) - line_number(a) + 1;
    block_columns(&first, &last);
    if (g) {
        each_block_part(op, 0, 0);
        end_visual();
        cur = s;
    } else if (op == '<' || op == '>') {
        end_visual();
        shift(s, line_end(z) + 1, op == '>', times);
        cur = first_nonblank(s);
    } else {
        int target = reg_target(r, op == 'y');
        each_block_part(op == 'y' ? 'y' : 'd', 0, target >= 0);
        if (target >= 0)
            reg_finish(target, BLOCK);
        end_visual();
        block_part(s, first, first, 0, &cur, &b);
        if (op == 'c')
            block_insert(s, lines, first, 0);
        else
            fix_cursor();
    }
}

/* An operator on the visual selection. */
static void visual_operator(int op, int g, int r, int count, int whole_lines)
{
    int a = min(visual_start, cur), z = max(visual_start, cur);
    if (mode == CTRL('V') && !whole_lines) {
        block_operator(op, g, r, count);
        return;
    }
    whole_lines |= mode == 'V';
    end_visual();
    apply(op, g, r, a, whole_lines ? z : z + 1, whole_lines ? LINES : EXCLUSIVE, count);
}

/* p over a selection. */
static void visual_paste(int name, int a, int z, int count)
{
    const struct reg *r = reg_of(name);
    int whole = mode == 'V';
    end_visual();
    if (whole) {
        a = line_start(a);
        delete(a, line_end(z) + 1);
        if (r->kind != LINES)
            insert(a, "\n", 1);
        cur = min(a, n - 1);
        paste(name, a < n, count);
        return;
    }
    delete(a, z + 1);
    if (r->kind == LINES)
        insert(a++, "\n", 1);
    cur = min(a, n - 1);
    paste(name, 1, count);
}

/* One command in visual mode. True once it has ended the selection itself. */
static int visual_command(void)
{
    int r = 0, k = key(), count = 0, a, z, p, kind;
    for (;;) {
        if (k == '"') {
            r = key();
            k = key();
        } else if (is_digit(k) && (k != '0' || count)) {
            count = read_count(&k);
        } else {
            break;
        }
    }
    int times = max(count, 1), block = mode == CTRL('V'), whole = mode == 'V';
    a = min(visual_start, cur);
    z = max(visual_start, cur);
    int lines = line_number(z) - line_number(a) + 1;
    switch (k) {
    case CLICK:
        end_visual();
        cur = mouse_at;
        fix_cursor();
        return 1;
    case DRAG:
        cur = mouse_at;
        return 0;
    case ESC: case 3:
        break;
    case 'v': case 'V': case CTRL('V'):
        if (k == mode)
            break;
        mode = k;
        return 0;
    case 'o': case 'O':
        p = cur;
        cur = visual_start;
        visual_start = p;
        return 0;
    case 'x': case KEY_DELETE:
        k = 'd';
        /* fall through */
    case 'd': case 'y': case 'c': case '<': case '>':
        visual_operator(k, 0, r, times, 0);
        return 1;
    case 's':
        visual_operator('c', 0, r, times, 0);
        return 1;
    case '~': case 'u': case 'U':
        visual_operator(k, 1, r, times, 0);
        return 1;
    case 'X': case 'D': case 'Y': case 'C': case 'S': case 'R': {
        int to_ends = block && (k == 'D' || k == 'C');
        if (to_ends)
            want = NONE;
        visual_operator(k == 'Y' ? 'y' : k == 'X' || k == 'D' ? 'd' : 'c', 0, r, times, !to_ends);
        return 1;
    }
    case 'J':
        end_visual();
        cur = a;
        join(lines, 1);
        return 1;
    case 'r':
        k = key();
        if (k < 32 || k >= 127)
            break;
        if (block)
            each_block_part('r', k, 0);
        end_visual();
        if (!block) {
            for (p = whole ? line_start(a) : a; p < (whole ? line_end(z) : min(z + 1, n)); p++) {
                if (t[p] != '\n')
                    set(p, k);
            }
        }
        cur = a;
        fix_cursor();
        return 1;
    case 'p': case 'P':
        if (!reg_of(r)) {
            error("Nothing in that register");
            break;
        }
        visual_paste(r, a, z, times);
        return 1;
    case ':':
        end_visual();
        set_line(command, "'<,'>");
        command_n = (int)strlen(command);
        if (prompt(':')) {
            set_line(last_ex, command);
            ex(last_ex);
            did = 0;
        }
        return 1;
    case 'I': case 'A':
        if (block) {
            int first, last, to_end = block_columns(&first, &last);
            end_visual();
            block_insert(line_start(a), lines, k == 'I' ? first : to_end ? NONE : last + 1, k == 'A');
            return 1;
        }
        end_visual();
        if (k == 'I')
            cur = whole ? first_nonblank(line_start(a)) : a;
        else
            cur = whole ? line_end(z) : min(z + 1, line_end(z));
        insert_mode(1, 'i');
        return 1;
    case 'i': case 'a':
        if (!object(k, key(), times, &a, &z, &kind))
            return 0;
        if (kind == LINES) {
            mode = 'V';
            visual_start = a;
            cur = z;
        } else {
            visual_start = visual_start == cur ? a : min(visual_start, a);
            cur = max(z - 1, a);
        }
        return 0;
    case 'g':
        k = key();
        if (k == 'J') {
            end_visual();
            cur = a;
            join(lines, 0);
            return 1;
        }
        if (k == '~' || k == 'u' || k == 'U') {
            visual_operator(k, 1, r, times, 0);
            return 1;
        }
        p = motion(k, 1, count, count > 0, 0, &kind);
        if (p >= 0)
            cur = p;
        return 0;
    case '$':
        cur = line_end(cur);
        want = NONE;
        return 0;
    default:
        p = motion(k, 0, count, count > 0, 0, &kind);
        if (p < 0) {
            feed_n = 0;
            return 0;
        }
        cur = p;
        if (!vertical)
            set_want();
        return 0;
    }
    end_visual();
    fix_cursor();
    return 1;
}

static void visual(int kind, int start, int end)
{
    mode = kind;
    visual_start = min(start, n - 1);
    cur = min(end, n - 1);
    while (!visual_command())
        ;
}

/* ---- the command line ------------------------------------------------------------------------------ */

/* Reads a line after : / or ? into `command`, with history on Up and Down. */
static int prompt(int kind)
{
    int before = mode, h = history_n, k;
    mode = kind;
    for (;;) {
        command[command_n] = '\0';
        k = key();
        if (k == ESC || k == 3 || k == ENTER || k == 13 || (k == BACKSPACE && !command_n))
            break;
        if (k == BACKSPACE) {
            command_n--;
        } else if (k == CTRL('U')) {
            command_n = 0;
        } else if (k == CTRL('W')) {
            while (command_n && command[command_n - 1] == ' ')
                command_n--;
            while (command_n && command[command_n - 1] != ' ')
                command_n--;
        } else if (k == KEY_UP || k == KEY_DOWN) {
            if (k == KEY_UP ? h <= max(history_n - HISTORY, 0) : h >= history_n)
                continue;
            h += k == KEY_UP ? -1 : 1;
            set_line(command, h == history_n ? "" : history[h % HISTORY]);
            command_n = (int)strlen(command);
        } else if (k == CTRL('R')) {
            const struct reg *r = reg_of(key());
            for (int i = 0; r && i < r->length && reg_text(r)[i] >= 32 && command_n < LINE - 1; i++)
                command[command_n++] = (char)reg_text(r)[i];
        } else if (k >= 32 && k < 127 && command_n < LINE - 1) {
            command[command_n++] = (char)k;
        }
    }
    mode = before;
    if (k != ENTER && k != 13)
        return 0;
    if (command_n)
        set_line(history[history_n++ % HISTORY], command);
    return 1;
}

static int read_number(const char **c)
{
    int x = 0;
    while (is_digit(**c))
        x = min(x * 10 + *(*c)++ - '0', 1 << 24);
    return x;
}

/* The text up to the next `delimiter`, moving *c past that. \ in front of one
   makes it an ordinary character. */
static void read_part(const char **c, char delimiter, char out[MESSAGE])
{
    int k = 0;
    while (**c && **c != delimiter) {
        if (**c == '\\' && (*c)[1]) {
            if ((*c)[1] != delimiter)
                out[k++] = '\\';
            ++*c;
        }
        out[k++] = *(*c)++;
    }
    out[k] = '\0';
    *c += **c != '\0';
}

/* One line number of an ex range: 5 . $ 'a /text/ with +N and -N. Returns 1,
   0 if there is none, or -1 after an error. */
static int address(const char **c, int *value)
{
    int here = line_number(cur), have = 1, p, wrapped = 0;
    char d = **c;
    *value = here;
    if (is_digit(d)) {
        *value = read_number(c);
    } else if (d == '.' || d == '$') {
        ++*c;
        if (d == '$')
            *value = total_lines();
    } else if (d == '\'') {
        ++*c;
        p = mark(**c);
        *c += **c != '\0';
        if (p < 0) {
            error("Mark not set");
            return -1;
        }
        *value = line_number(p);
    } else if (d == '/' || d == '?') {
        char text[MESSAGE];
        ++*c;
        read_part(c, d, text);
        if (text[0])
            set_pattern(text);
        p = find(d == '/' ? line_end(cur) : line_start(cur), d == '?', &wrapped);
        if (p < 0) {
            error("Pattern not found");
            return -1;
        }
        *value = line_number(p);
    } else {
        have = 0;
    }
    while (**c == '+' || **c == '-') {
        int sign = *(*c)++ == '+' ? 1 : -1;
        *value += sign * (is_digit(**c) ? read_number(c) : 1);
        have = 1;
    }
    *value = max(*value, 0);
    return have;
}

/* :s - `arg` is /pattern/replacement/flags. Works from the line at `a` to the
   one ending at `stop`. */
static void substitute(int a, int stop, const char *arg, int quiet)
{
    char from[MESSAGE], to[MESSAGE], whole[LINE];
    if (!*arg || is_alpha(*arg) || is_digit(*arg) || *arg == ' ') {
        if (!last_sub[0]) {
            error("No previous substitute");
            return;
        }
        set_line(whole, last_sub); /* flags given after a bare :s are added */
        append(whole, LINE, arg);
        arg = whole;
    } else if (arg != last_sub) {
        set_line(last_sub, arg);
    }
    char delimiter = *arg++;
    read_part(&arg, delimiter, from);
    read_part(&arg, delimiter, to);
    if (from[0]) {
        set_pattern(from);
    } else if (!pattern[0]) {
        error("No previous search pattern");
        return;
    }
    int all = strchr(arg, 'g') != 0, case_before = ignore_case;
    if (strchr(arg, 'i'))
        ignore_case = 1;
    else if (strchr(arg, 'I'))
        ignore_case = 0;
    int count = 0, lines = 0, last_line = NONE;
    for (int p = a; p <= stop && p < n;) {
        int end, q = match_in_line(p, &end);
        if (q < 0) {
            p = line_end(p) + 1;
            continue;
        }
        /* build the replacement: & is the match, \r or \n a line break */
        byte text[512];
        int length = 0;
        for (const char *c = to; *c; c++) {
            int whole_match = *c == '&', ch = *c;
            if (*c == '\\' && c[1]) {
                ch = *++c;
                whole_match = ch == '0';
                ch = ch == 'n' || ch == 'r' ? '\n' : ch == 't' ? '\t' : ch;
            }
            for (int i = q; whole_match && i < end && length < (int)sizeof text; i++)
                text[length++] = t[i];
            if (!whole_match && length < (int)sizeof text)
                text[length++] = (byte)ch;
        }
        if (n - (end - q) + length > TEXT_CAP) {
            error("Not enough room: the text would be too big");
            break;
        }
        delete(q, end);
        insert(q, text, length);
        count++;
        int s = line_start(q);
        lines += s != last_line;
        last_line = s;
        stop += length - (end - q);
        p = !all ? line_end(q + length) + 1 : q + length + (end == q);
    }
    ignore_case = case_before;
    if (!count) {
        if (!quiet)
            not_found();
        return;
    }
    cur = first_nonblank(line_start(last_line));
    if (!quiet && count > 1) {
        say_count(count, " substitutions on ");
        append_num(message, lines);
        append(message, MESSAGE, lines == 1 ? " line" : " lines");
    }
}

/* :g/pattern/command - runs the command on every line that matches (with
   invert, every other line), from the bottom up. */
static void global(int l1, int l2, const char *arg, int invert)
{
    char text[MESSAGE], cmd[LINE];
    int hits = 0, end;
    if (!*arg) {
        error("Give a pattern: :g/pattern/command");
        return;
    }
    char delimiter = *arg++;
    read_part(&arg, delimiter, text);
    if (text[0])
        set_pattern(text);
    set_line(cmd, arg);
    for (int s = line_at(l2); l1 <= l2; l2--) {
        if ((match_in_line(s, &end) >= 0) != invert) {
            hits++;
            if (!strcmp(cmd, "d") || !strcmp(cmd, "delete")) {
                delete(s, line_end(s) + 1);
            } else if (cmd[0] == 's') {
                substitute(s, line_end(s), cmd + 1, 1);
            } else if (cmd[0] && strcmp(cmd, "p")) { /* neither: just count them */
                cur = s;
                ex(cmd);
            }
        }
        if (!s)
            break;
        s = line_start(s - 1);
    }
    if (!hits) {
        not_found();
        return;
    }
    cur = first_nonblank(line_start(cur));
    say_count(hits, hits == 1 ? " line matched" : " lines matched");
}

static void set_options(char *arg)
{
    static const struct {
        const char *name, *abbreviation;
        int *value;
    } options[] = {
        { "number", "nu", &number }, { "wrap", "wrap", &wrap }, { "ignorecase", "ic", &ignore_case },
        { "hlsearch", "hls", &show_matches }, { "autoindent", "ai", &auto_indent }, { "expandtab", "et", &expand_tabs },
    };
    enum { OPTIONS = sizeof options / sizeof options[0] };
    if (!*arg || !strcmp(arg, "all")) {
        say("");
        for (int i = 0; i < OPTIONS; i++) {
            append(message, MESSAGE, *options[i].value ? "  " : "  no");
            append(message, MESSAGE, options[i].name);
        }
        append(message, MESSAGE, "  tabstop=");
        append_num(message, tabs);
        return;
    }
    redraw = 1;
    for (char *next; *arg; arg = next) {
        next = strchr(arg, ' ');
        if (next)
            *next++ = '\0';
        else
            next = arg + strlen(arg);
        if (!*arg)
            continue;
        char *value = strchr(arg, '=');
        if (value)
            *value++ = '\0';
        if (!strcmp(arg, "ts") || !strcmp(arg, "tabstop") || !strcmp(arg, "sw") || !strcmp(arg, "shiftwidth")) {
            int v;
            if (!value || !parse_int(value, &v) || v < 1 || v > 16) {
                error("Tab stops go from 1 to 16");
                return;
            }
            tabs = v;
            continue;
        }
        int i = 0, off = 0;
        for (; i < OPTIONS; i++) {
            off = starts_with(arg, "no") && (!strcmp(arg + 2, options[i].name) || !strcmp(arg + 2, options[i].abbreviation));
            if (off || !strcmp(arg, options[i].name) || !strcmp(arg, options[i].abbreviation))
                break;
        }
        if (i == OPTIONS) {
            error("Unknown option: ");
            append(message, MESSAGE, arg);
            return;
        }
        *options[i].value = !off;
        if (options[i].value == &show_matches)
            highlight = !off;
    }
}

static void list_registers(void)
{
    page[0] = '\0';
    append(page, sizeof page, "--- Registers ---");
    for (int i = 0; i < REG_HIDDEN; i++) {
        const struct reg *r = &regs[i];
        char entry[] = "\n\"x  ";
        if (!r->length)
            continue;
        entry[2] = (char)(!i ? '"' : i == REG_YANK ? '0' : 'a' + i - 1);
        append(page, sizeof page, entry);
        if (r->kind == LINES)
            append(page, sizeof page, "(lines) ");
        for (int k = 0; k < min(r->length, max(cols - 8, 10)); k++) {
            int c = reg_text(r)[k];
            char shown_as[3] = { (char)c, '\0', '\0' };
            if (c < 32) {
                shown_as[0] = '^';
                shown_as[1] = (char)(c + 64);
            }
            append(page, sizeof page, shown_as);
        }
    }
    more = page;
}

static void list_marks(void)
{
    page[0] = '\0';
    append(page, sizeof page, "mark line  col");
    for (int i = 0; i < MARKS; i++) {
        char line[MESSAGE] = "\n x  ";
        if (marks[i] >= n)
            continue;
        line[2] = (char)(i < 26 ? 'a' + i : i == MARK_JUMP ? '\'' : i == MARK_VISUAL_START ? '<' : '>');
        append_num(line, line_number(marks[i]));
        append(line, MESSAGE, "  ");
        append_num(line, marks[i] - line_start(marks[i]));
        append(page, sizeof page, line);
    }
    more = page;
}

static void show_info(void)
{
    int total = total_lines();
    say("\"");
    append(message, MESSAGE, path[0] ? path : "[No Name]");
    append(message, MESSAGE, dirty() ? "\" [Modified] " : "\" ");
    append_num(message, total);
    append(message, MESSAGE, total == 1 ? " line --" : " lines --");
    append_num(message, line_number(cur) * 100 / total);
    append(message, MESSAGE, "%--");
}

/* ---- files ----------------------------------------------------------------------------------------- */

static void load(const char *name)
{
    char given[LINE];
    int total = 0, ok = 1, k = 1, file = -1;
    set_line(given, name);
    say("\"");
    append(message, MESSAGE, given);
    append(message, MESSAGE, "\" ");
    if (is_folder(given)) {
        append(message, MESSAGE, "is a folder");
        ok = 0;
    } else if ((file = file_open(given, READ_ONLY)) < 0) {
        append(message, MESSAGE, "[New]");
    } else {
        while (total <= MAX_FILE && (k = file_read(file, t + total, (size_t)min(4096, MAX_FILE + 1 - total))) > 0)
            total += k;
        file_close(file);
        ok = k >= 0 && total <= MAX_FILE;
        if (k < 0) {
            append(message, MESSAGE, error_text(k));
        } else if (!ok) {
            append(message, MESSAGE, "is too big: vi edits files up to 256 KB");
        } else {
            int partial = total && t[total - 1] != '\n';
            append_num(message, count_lines(0, total) + partial);
            append(message, MESSAGE, "L, ");
            append_num(message, total);
            append(message, MESSAGE, partial ? "B [noeol]" : "B");
        }
    }
    n = ok ? total : 0;
    if (!n || t[n - 1] != '\n')
        t[n++] = '\n';
    cur = top = left = want = undo_top = depth = saved_depth = last_visual_mode = 0;
    redo_top = UNDO_CAP;
    update_shadow(0);
    for (int i = 0; i < MARKS; i++)
        marks[i] = NONE;
    set_line(path, ok ? given : ""); /* so :w cannot overwrite what could not be read */
    message_error = !ok;
    redraw = 1;
}

static void file_error(const char *what, const char *name, int code)
{
    error(what);
    append(message, MESSAGE, name);
    append(message, MESSAGE, ": ");
    append(message, MESSAGE, error_text(code));
}

static void read_into(const char *name, int where)
{
    byte buffer[1024];
    int k, p = where, file = file_open(name, READ_ONLY);
    if (file < 0) {
        file_error("Can't read ", name, file);
        return;
    }
    while ((k = file_read(file, buffer, sizeof buffer)) > 0 && insert(p, buffer, k))
        p += k;
    file_close(file);
    if (p > where && t[p - 1] != '\n')
        insert(p, "\n", 1);
    cur = first_nonblank(min(where, n - 1));
}

/* Writes t[a..b) to a file; `whole` says that is all of the text. */
static int save(const char *name, int a, int b, int whole)
{
    commit();
    int k = 1, p = a, file = file_open(name, WRITE_ONLY | CREATE | TRUNCATE);
    if (file < 0) {
        file_error("Can't write ", name, file);
        return 0;
    }
    if (whole && n == 1)
        b = a; /* an empty buffer is saved as an empty file */
    while (p < b && (k = file_write(file, t + p, (size_t)min(b - p, 4096))) > 0)
        p += k;
    file_close(file);
    if (p < b) {
        error("Write failed: the disk may be full");
        return 0;
    }
    say("\"");
    append(message, MESSAGE, name);
    append(message, MESSAGE, "\" ");
    append_num(message, count_lines(a, b));
    append(message, MESSAGE, "L, ");
    append_num(message, b - a);
    append(message, MESSAGE, "B written");
    if (whole && !strcmp(name, path))
        saved_depth = depth;
    return 1;
}

/* ---- ex commands ------------------------------------------------------------------------------------- */

/* Does `name` spell command `whole`, at least as far as `shortest`? */
static int is(const char *name, const char *shortest, const char *whole)
{
    return starts_with(whole, name) && starts_with(name, shortest);
}

/* The place just after line `line` (0: the very start). */
static int after_line(int line) { return line ? line_end(line_at(line)) + 1 : 0; }

/* :m and :t (:co) */
static void move_lines(int l1, int l2, const char *arg, int copying)
{
    int to, from = line_at(l1), end = after_line(l2), length = end - from, where;
    if (address(&arg, &to) <= 0) {
        error("Give a line number to move or copy to");
        return;
    }
    to = min(to, total_lines());
    if (copying) {
        where = after_line(to);
        duplicate(from, end, where);
    } else {
        if (to >= l1 && to < l2) {
            error("Cannot move lines into themselves");
            return;
        }
        if (to == l2)
            return;
        /* keep the lines in the hidden register while they move */
        reg_begin(REG_HIDDEN, 0);
        reg_add(t + from, length);
        reg_finish(REG_HIDDEN, LINES);
        if (!regs[REG_HIDDEN].length)
            return;
        delete(from, end);
        where = after_line(to > l2 ? to - (l2 - l1 + 1) : to);
        insert(where, reg_text(&regs[REG_HIDDEN]), length);
    }
    cur = first_nonblank(line_start(where + length - 1));
}

static void put_lines(int name, int line)
{
    const struct reg *r = reg_of(name);
    if (!r) {
        error("Nothing in that register");
    } else if (r->kind == LINES) {
        cur = line_at(line);
        paste(name, !line, 1);
    } else {
        cur = after_line(line);
        insert(cur, reg_text(r), r->length);
        insert(cur + r->length, "\n", 1);
    }
}

static void ex(const char *c)
{
    int here = line_number(cur), last = total_lines(), l1 = here, l2 = here, ranged = 0;
    char name[LINE];
    while (*c == ':' || *c == ' ')
        c++;
    if (*c == '%') {
        c++;
        l1 = 1;
        l2 = last;
        ranged = 1;
    } else {
        ranged = address(&c, &l1);
        l2 = l1;
        while (ranged >= 0 && (*c == ',' || *c == ';')) {
            c++;
            ranged = address(&c, &l2) < 0 ? -1 : 1;
        }
        if (ranged < 0)
            return;
    }
    if (l1 > l2) {
        int swap = l1;
        l1 = l2;
        l2 = swap;
    }
    while (*c == ' ')
        c++;
    int k = 0;
    while (is_alpha(*c))
        name[k++] = *c++;
    if (!k && *c && strchr("&<>!=", *c)) {
        do
            name[k++] = *c++;
        while (*c == name[0]);
    }
    name[k] = '\0';
    int bang = *c == '!';
    c += bang;
    while (*c == ' ')
        c++;
    if (l2 > last) {
        if (name[0]) {
            error("Invalid range");
            return;
        }
        l2 = last;
    }
    l1 = max(min(l1, last), 1);
    int a = line_at(l1), b = line_at(l2), first = name[0];
    char given[LINE];
    set_line(given, *c ? c : path);
    if (!first) {
        if (ranged) {
            marks[MARK_JUMP] = cur;
            cur = first_nonblank(b);
        }
    } else if (is(name, "w", "write") || !strcmp(name, "wq") || is(name, "x", "xit") || is(name, "exi", "exit")) {
        if (!given[0]) {
            error("No file name: use :w name");
            return;
        }
        if (!path[0])
            set_line(path, given);
        if ((first == 'w' || dirty()) && !save(given, ranged ? a : 0, ranged ? line_end(b) + 1 : n, !ranged))
            return;
        quit = !is(name, "w", "write");
    } else if (is(name, "q", "quit") || is(name, "qa", "qall") || is(name, "e", "edit")) {
        if (dirty() && !bang)
            error("No write since last change (add ! to override)");
        else if (first == 'q')
            quit = 1;
        else if (given[0])
            load(given);
        else
            error("No file name");
    } else if (is(name, "sav", "saveas") || is(name, "r", "read")) {
        if (!*c) {
            error("Give a file name");
        } else if (first == 'r') {
            read_into(given, after_line(l2));
        } else if (save(given, 0, n, 1)) {
            set_line(path, given);
            saved_depth = depth;
        }
    } else if (is(name, "f", "file")) {
        if (*c) {
            set_line(path, given);
            saved_depth = NONE;
        }
        show_info();
    } else if (is(name, "s", "substitute") || first == '&') {
        substitute(a, line_end(b), c, 0);
    } else if (is(name, "g", "global") || is(name, "v", "vglobal")) {
        global(ranged ? l1 : 1, ranged ? l2 : last, c, bang || first == 'v');
    } else if (is(name, "d", "delete") || is(name, "y", "yank")) {
        int keep = cur;
        apply(first, 0, *c, a, b, LINES, 1);
        if (first == 'y')
            cur = keep;
    } else if (is(name, "m", "move") || !strcmp(name, "t") || is(name, "co", "copy")) {
        move_lines(l1, max(l2, 1), c, first != 'm');
    } else if (is(name, "j", "join")) {
        cur = a;
        join(l2 - l1 + 1, !bang);
    } else if (first == '>' || first == '<') {
        shift(a, line_end(b) + 1, first == '>', k);
        cur = first_nonblank(a);
    } else if (is(name, "pu", "put")) {
        put_lines(*c, l2);
    } else if (is(name, "u", "undo") || is(name, "red", "redo")) {
        undo(first == 'r');
    } else if (is(name, "noh", "nohlsearch")) {
        highlight = 0;
    } else if (is(name, "se", "set")) {
        set_line(given, c);
        set_options(given);
    } else if (is(name, "reg", "registers") || is(name, "di", "display")) {
        list_registers();
    } else if (!strcmp(name, "marks")) {
        list_marks();
    } else if (is(name, "h", "help")) {
        more = help;
    } else if (!strcmp(name, "k") || is(name, "mar", "mark")) {
        if (is_lower(*c))
            marks[*c - 'a'] = b;
        else
            error("Give a mark letter, a to z");
    } else if (first == '=') {
        say_count(ranged ? l2 : last, "");
    } else if (first == '!') {
        error("Shell commands are not supported in vi");
    } else {
        error("Not an editor command: ");
        append(message, MESSAGE, name);
    }
}

/* ---- normal mode ---------------------------------------------------------------------------------------- */

static void move(int k, int g, int count)
{
    int kind, p = motion(k, g, count, count > 0, 0, &kind);
    if (p < 0) {
        feed_n = 0;
        return;
    }
    cur = p;
    fix_cursor();
    if (!vertical)
        set_want();
    if (k == '$' || k == KEY_END)
        want = NONE;
}

static void scroll_command(int c, int count)
{
    int height = text_rows(), lines = max(count, 1), p;
    int step = c == CTRL('D') || c == CTRL('F') || c == CTRL('E') ? 1 : -1;
    if ((c == CTRL('D') || c == CTRL('U')) && !count)
        lines = max(height / 2, 1);
    else if (c == CTRL('F') || c == CTRL('B'))
        lines *= max(height - 2, 1);
    int new_top = go_lines(top, step * lines);
    if (c == CTRL('E') || c == CTRL('Y')) {
        if (new_top >= 0)
            top = new_top;
        int last = go_down(top, visible_lines() - 1), line = line_start(cur);
        if (line < top || line > last)
            cur = at_column(line < top ? top : last, want, 0);
        return;
    }
    p = go_lines(cur, step * lines);
    if (p < 0) {
        feed_n = 0;
        return;
    }
    if (new_top >= 0)
        top = new_top;
    cur = c == CTRL('F') || c == CTRL('B') ? first_nonblank(p) : at_column(p, want, 0);
}

/* `.`: a new count replaces the one the change was made with. */
static void repeat_change(int count)
{
    char number_text[12];
    int i = 0, name = 0;
    if (!last_n)
        return;
    if (!count) {
        push_keys(last_change, last_n);
        return;
    }
    if (last_change[0] == '"' && last_n >= 2)
        i = name = 2;
    while (i < last_n && is_digit(last_change[i]))
        i++;
    push_keys(last_change + i, last_n - i);
    push_text(num_text(count, number_text));
    push_keys(last_change, name);
}

static void play_macro(int count)
{
    int r = key();
    if (r == '@')
        r = last_macro;
    if (r == ':') {
        last_macro = r;
        while (last_ex[0] && count-- && push_text("\n") && push_text(last_ex) && push_text(":"))
            ;
        return;
    }
    const struct reg *g = r ? reg_of(r) : 0;
    if (!g) {
        error("Nothing in that register");
        return;
    }
    last_macro = r;
    while (count-- && push_keys(reg_text(g), g->length))
        ;
}

static void record_macro(void)
{
    if (macro_reg) {
        int i = reg_index(macro_reg);
        reg_begin(i, macro_reg <= 'Z');
        reg_add(macro, max(macro_n - 1, 0)); /* without this q */
        reg_finish(i, EXCLUSIVE);
        macro_reg = 0;
        return;
    }
    int r = key();
    if (is_alpha(r)) {
        macro_reg = r;
        macro_n = 0;
    }
}

static void replace_chars(int count)
{
    int r = key();
    if (r == ESC || r == 3 || r >= 0x100 || cur + count > line_end(cur)) {
        feed_n = 0;
    } else if (r == ENTER || r == 13) {
        delete(cur, cur + count);
        insert(cur++, "\n", 1);
    } else {
        while (count--)
            set(cur++, r);
        cur--;
    }
}

static void normal(void)
{
    int r = 0, k = key(), count = 0, kind, p;
    message[0] = '\0';
    for (;;) {
        if (k == '"') {
            r = key();
            if (r != '_' && reg_index(r) < 0)
                return;
            k = key();
        } else if (is_digit(k) && (k != '0' || count)) {
            count = read_count(&k);
        } else {
            break;
        }
    }
    int times = max(count, 1);
    switch (k) {
    case CLICK:
        cur = mouse_at;
        fix_cursor();
        set_want();
        break;
    case PASTE:
        paste('+', 1, 1);
        break;
    case DRAG:
        visual('v', press_at, mouse_at);
        break;
    case ESC:
        break;
    case 3:
        say("Type :q! and press Enter to quit without saving");
        break;
    case ':':
        command[0] = '\0';
        if (count) {
            append(command, LINE, ".,.+");
            char space[12];
            append(command, LINE, num_text(count - 1, space));
        }
        command_n = (int)strlen(command);
        if (prompt(':')) {
            set_line(last_ex, command);
            ex(last_ex);
            did = 0; /* . does not repeat : commands */
        }
        break;
    case 'a':
        cur += at(cur) != '\n';
        insert_mode(times, 'i');
        break;
    case 'I':
        cur = first_nonblank(line_start(cur));
        insert_mode(times, 'i');
        break;
    case 'A':
        cur = line_end(cur);
        insert_mode(times, 'i');
        break;
    case 'i': case 'R':
        insert_mode(times, k);
        break;
    case 'o': case 'O':
        open_line(k == 'O');
        insert_mode(1, 'i');
        p = line_start(cur); /* a count repeats the new line */
        while (--times > 0)
            duplicate(p, line_end(p) + 1, line_end(p) + 1);
        break;
    case 'v': case 'V': case CTRL('V'):
        visual(k, cur, cur);
        break;
    case 'd': case 'c': case 'y': case '<': case '>':
        operator(k, 0, r, count);
        break;
    case 'x': case 'X': case 's': case KEY_DELETE:
        p = motion(k == 'X' ? 'h' : 'l', 0, times, count > 0, 'd', &kind);
        if (p >= 0)
            apply(k == 's' ? 'c' : 'd', 0, r, min(cur, p), max(cur, p), EXCLUSIVE, 1);
        else if (k == 's')
            insert_mode(1, 'i');
        else
            feed_n = 0;
        break;
    case 'D': case 'C':
        apply(lower(k), 0, r, cur, line_end(go_down(cur, times - 1)), EXCLUSIVE, 1);
        break;
    case 'S': case 'Y':
        apply(k == 'S' ? 'c' : 'y', 0, r, cur, go_down(cur, times - 1), LINES, 1);
        break;
    case 'p': case 'P':
        paste(r, k == 'P', times);
        break;
    case 'u': case CTRL('R'):
        while (times-- && undo(k != 'u'))
            ;
        did = 0;
        fix_cursor();
        break;
    case '.':
        repeat_change(count);
        break;
    case 'J':
        join(times, 1);
        break;
    case 'r':
        replace_chars(times);
        break;
    case '~':
        for (; times-- && at(cur) != '\n'; cur++)
            set(cur, change_case('~', t[cur]));
        fix_cursor();
        break;
    case 'm':
        k = key();
        if (is_lower(k))
            marks[k - 'a'] = cur;
        break;
    case 'q':
        record_macro();
        break;
    case '@':
        play_macro(times);
        break;
    case 'Z':
        k = key();
        if (k == 'Z' || k == 'Q')
            ex(k == 'Z' ? "x" : "q!");
        break;
    case 'z':
        k = key();
        p = line_start(cur);
        if (k == ENTER || k == 13)
            cur = first_nonblank(p);
        if (k == ENTER || k == 13 || k == 't')
            top = p;
        else if (k == '.' || k == 'z')
            top = back_rows(p, text_rows() / 2);
        else if (k == '-' || k == 'b')
            top = back_rows(p, text_rows() - 1);
        break;
    case 'g':
        k = key();
        if (k == 'J') {
            join(times, 0);
        } else if (k == 'v') {
            if (last_visual_mode)
                visual(last_visual_mode, last_visual_start, last_visual_cur);
        } else if (k == '~' || k == 'u' || k == 'U') {
            operator(k, 1, r, count);
        } else if (k == 'I') {
            cur = line_start(cur);
            insert_mode(times, 'i');
        } else {
            move(k, 1, count);
        }
        break;
    case KEY_PAGE_UP: case KEY_PAGE_DOWN:
        scroll_command(k == KEY_PAGE_UP ? CTRL('B') : CTRL('F'), count);
        break;
    case CTRL('D'): case CTRL('U'): case CTRL('F'): case CTRL('B'): case CTRL('E'): case CTRL('Y'):
        scroll_command(k, count);
        break;
    case CTRL('G'):
        show_info();
        break;
    case CTRL('A'): case CTRL('X'):
        increment(k == CTRL('A') ? times : -times);
        break;
    case '&':
        if (last_sub[0])
            substitute(line_start(cur), line_end(cur), last_sub, 0);
        break;
    default:
        move(k, 0, count);
    }
}

int main(int argc, char **argv)
{
    in_window = window_open();
    if (!in_window) {
        raw_keys(1);
        screen_clear();
    }
    for (int i = 0; i < MARKS; i++)
        marks[i] = NONE;
    t[n++] = '\n';
    update_shadow(0);
    if (argc > 1)
        load(argv[1]);
    while (!quit) {
        record_n = record_bad = did = 0;
        recording = 1;
        normal();
        recording = 0;
        commit();
        if (did && !record_bad && record_n) {
            memcpy(last_change, record, (size_t)record_n);
            last_n = record_n;
        }
        mode = 'n';
        fix_cursor();
    }
    leave();
    return 0;
}
