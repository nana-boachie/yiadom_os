/* files [folder]: a file browser window: open, preview, search, rename, delete, copy and move.

   One row per file or folder, folders first. Enter or a double-click opens
   the item in the right program (vi, paint, or a new terminal for programs
   and scripts); Space shows a preview. Typing filters the folder by name.
   Ctrl+C, Ctrl+X and Ctrl+V copy and move; a right-click opens a menu.
   Delete moves things to /home/Trash, where they can be put back. */
#include "sys.h"

enum {
    MAX_ITEMS = 512, NAME = 32, LINE = 161,
    ROW = 18,
    TOP = 40, /* the path bar, and the column header or search box */
    ENTER = 10, BACKSPACE = 8, ESC = 27,
};
#define CTRL(c) ((c) & 0x1F)

#define BACK 0x16191Eu
#define BAR 0x22262Eu
#define TEXT 0xC8CDD5u
#define DIM 0x5C6370u
#define SELECT 0x2B4F81u
#define ERROR 0xFF6B6Bu
#define GOOD 0x8AE234u
#define FOLDER_COLOR 0xFCE94Fu
#define EDGE 0x2C313Au
#define PREVIEW_BACK 0x101317u

enum { UP, FOLDER, PROGRAM, SCRIPT, PICTURE, PLAIN };
static const struct {
    const char *label;
    uint32_t color;
} kinds[] = {
    { "", FOLDER_COLOR }, { "Folder", FOLDER_COLOR }, { "Program", 0x8AE234 },
    { "Script", 0x34E2E2 }, { "Picture", 0xD49BE8 }, { "Text", 0x6FA8F5 },
};

/* What the bottom line is busy with. */
enum { BROWSE, NEW_FILE, NEW_FOLDER, RENAME, CONFIRM_DELETE, CONFIRM_DELETE_ALL, CONFIRM_EMPTY, MENU };

/* Deleted things wait here. The list in ORIGINS remembers where each came
   from: its name in the Trash, a tab, and the path it had. */
#define TRASH "/home/Trash"
#define ORIGINS ".origins"

enum { M_OPEN, M_PREVIEW, M_RENAME, M_DELETE, M_COPY, M_CUT, M_PASTE, M_NEW_FILE, M_NEW_FOLDER,
       M_TRASH /* or put back */, M_EMPTY, MENU_ITEMS };
static const char *const menu[] = {
    "Open", "Preview", "Rename", "Delete", "Copy", "Cut", "Paste", "New file", "New folder",
    "Open Trash", "Empty Trash",
};

static int width, height;
static struct entry items[MAX_ITEMS];
static uint16_t view[MAX_ITEMS]; /* the items shown, in order */
static int count, shown, selected, top;
static uint32_t signature; /* changes when the folder does */
static char cwd[PATH_SIZE], clip[PATH_SIZE];
static int clip_cut, by_size, preview, mode;
static char search[NAME], input[NAME];
static char last_trashed[NAME]; /* its name in the Trash: Ctrl+Z puts it back */
static char target[NAME]; /* the item a prompt or confirmation is about */
static char message[LINE];
static int message_error;
static int menu_x, menu_y, menu_selected;
static uint32_t last_click;
static int last_click_row = -1;
static char preview_text[8193];
static int preview_length;

static int min(int a, int b) { return a < b ? a : b; }
static int max(int a, int b) { return a > b ? a : b; }

static void copy_text(char *to, size_t size, const char *from)
{
    to[0] = '\0';
    append(to, size, from);
}

static void say(const char *a, const char *b, const char *c, int error)
{
    copy_text(message, LINE, a);
    append(message, LINE, b);
    append(message, LINE, c);
    message_error = error;
}

static void say_failed(const char *what, const char *name, int code)
{
    say(what, name, ": ", 1);
    append(message, LINE, error_text(code));
}

static int in_trash(void) { return starts_with(cwd, TRASH) && (!cwd[sizeof TRASH - 1] || cwd[sizeof TRASH - 1] == '/'); }
static int at_trash(void) { return !strcmp(cwd, TRASH); }

static int is_up(const struct entry *item) { return !strcmp(item->name, ".."); }

static int ends_with(const char *text, const char *end)
{
    size_t a = strlen(text), b = strlen(end);
    return a >= b && !strcmp(text + a - b, end);
}

static int kind_of(const struct entry *item)
{
    if (item->is_folder)
        return is_up(item) ? UP : FOLDER;
    return !strcmp(cwd, "/bin") ? PROGRAM : ends_with(item->name, ".sh") ? SCRIPT
         : ends_with(item->name, ".pnt") ? PICTURE : PLAIN;
}

static struct entry *current(void) { return selected < shown ? &items[view[selected]] : 0; }

/* The selected item's name; "" for none or the way up. */
static const char *current_name(void)
{
    const struct entry *item = current();
    return item && !is_up(item) ? item->name : "";
}

/* ---- the list ------------------------------------------------------------- */

static int side_preview(void) { return width >= 640; }
static int list_width(void) { return preview && side_preview() ? width / 2 : width; }

static int list_rows(void)
{
    int room = height - TOP - ROW;
    if (preview && !side_preview())
        room /= 2;
    return max(room / ROW, 1);
}

static void keep_in_view(void)
{
    int rows = list_rows();
    selected = max(min(selected, shown - 1), 0);
    top = min(top, selected);
    top = max(top, selected + 1 - rows);
    top = max(min(top, shown - rows), 0);
}

static int before(const struct entry *a, const struct entry *b)
{
    int rank_a = is_up(a) ? 0 : a->is_folder ? 1 : 2, rank_b = is_up(b) ? 0 : b->is_folder ? 1 : 2;
    if (rank_a != rank_b)
        return rank_a < rank_b;
    if (by_size && !a->is_folder && a->size != b->size)
        return a->size > b->size;
    const char *x = a->name, *y = b->name;
    while (*x && lower(*x) == lower(*y)) {
        x++;
        y++;
    }
    return lower(*x) < lower(*y);
}

/* Builds the sorted list of the items that match the search. */
static void filter(void)
{
    shown = 0;
    for (int i = 0; i < count; i++) {
        if (search[0] && (is_up(&items[i]) || !contains(items[i].name, search, 1)))
            continue;
        int at = shown++;
        for (; at > 0 && before(&items[i], &items[view[at - 1]]); at--)
            view[at] = view[at - 1];
        view[at] = (uint16_t)i;
    }
    keep_in_view();
}

static void select_name(const char *name)
{
    for (int i = 0; i < shown; i++) {
        if (!strcmp(items[view[i]].name, name))
            selected = i;
    }
    keep_in_view();
}

/* Reads the folder again, keeping the selection on the same name. */
static void load(void)
{
    char keep[NAME];
    copy_text(keep, NAME, current() ? current()->name : "");
    count = 0;
    signature = 0;
    if (strcmp(cwd, "/")) {
        copy_text(items[0].name, NAME, "..");
        items[0].is_folder = 1;
        items[0].size = 0;
        count = 1;
    }
    int folder = file_open(cwd, READ_ONLY);
    if (folder < 0) {
        say_failed("Can't open ", cwd, folder);
    } else {
        while (count < MAX_ITEMS && folder_next(folder, &items[count])) {
            const struct entry *item = &items[count];
            if (at_trash() && !strcmp(item->name, ORIGINS))
                continue;
            count++;
            for (const char *c = item->name; *c; c++)
                signature = signature * 31 + (uint8_t)*c;
            signature = signature * 31 + item->size + item->is_folder;
        }
        file_close(folder);
    }
    filter();
    if (keep[0])
        select_name(keep);
}

static void open_folder(const char *name)
{
    char next[PATH_SIZE], from[NAME] = "";
    if (!strcmp(name, "..")) {
        copy_text(from, NAME, base_name(cwd)); /* going up selects where we came from */
        copy_text(next, PATH_SIZE, cwd);
        size_t end = strlen(next);
        while (end > 1 && next[end - 1] != '/')
            end--;
        next[end > 1 ? end - 1 : 1] = '\0';
    } else {
        join_path(next, cwd, name);
    }
    copy_text(cwd, PATH_SIZE, next);
    search[0] = '\0';
    selected = top = count = shown = 0;
    load();
    if (from[0])
        select_name(from);
}

/* ---- the preview ------------------------------------------------------------ */

static void load_preview(const struct entry *item)
{
    char path[PATH_SIZE];
    int n, file;
    preview_length = 0;
    join_path(path, cwd, item->name);
    if (item->is_folder || (file = file_open(path, READ_ONLY)) < 0)
        return;
    while (preview_length < 8192 && (n = file_read(file, preview_text + preview_length, (size_t)(8192 - preview_length))) > 0)
        preview_length += n;
    file_close(file);
}

static char *size_text(uint32_t size, char space[16])
{
    char number[12];
    const char *unit = " B";
    space[0] = '\0';
    if (size >= 1024) {
        int megabytes = size >= 1024 * 1024;
        size = megabytes ? (size / 1024 * 10 + 512) / 1024 : (size * 10 + 512) / 1024; /* in tenths */
        unit = megabytes ? " MB" : " KB";
        append(space, 16, num_text((int)(size / 10), number));
        append(space, 16, ".");
        size %= 10;
    }
    append(space, 16, num_text((int)size, number));
    append(space, 16, unit);
    return space;
}

static void preview_folder(const struct entry *item, int x, int y)
{
    char path[PATH_SIZE], line[48], number[12];
    struct entry entry;
    int files = 0, folders = 0;
    if (is_up(item)) {
        draw_text(x, y, "The folder above this one", DIM, PREVIEW_BACK);
        return;
    }
    join_path(path, cwd, item->name);
    int folder = file_open(path, READ_ONLY);
    while (folder >= 0 && folder_next(folder, &entry)) {
        folders += entry.is_folder != 0;
        files += !entry.is_folder;
    }
    if (folder >= 0)
        file_close(folder);
    copy_text(line, sizeof line, num_text(files, number));
    append(line, sizeof line, " files, ");
    append(line, sizeof line, num_text(folders, number));
    append(line, sizeof line, " folders");
    draw_text(x, y, item->name, FOLDER_COLOR, PREVIEW_BACK);
    draw_text(x, y + 20, line, TEXT, PREVIEW_BACK);
}

static void draw_preview(void)
{
    int x = 0, y = TOP + list_rows() * ROW + 1;
    if (side_preview()) {
        x = list_width() + 1;
        y = TOP;
    }
    int w = width - x, h = height - ROW - y, binary = 0;
    draw_fill(x - 1, y, 1, h, DIM);
    draw_fill(x, y, w, h, PREVIEW_BACK);
    const struct entry *item = current();
    if (!item)
        return;
    int columns = min(max((w - 16) / 8, 1), LINE), rows = max((h - 8) / 16, 1), kind = kind_of(item);
    x += 8;
    y += 4;
    if (item->is_folder) {
        preview_folder(item, x, y);
        return;
    }
    load_preview(item);
    for (int i = 0; i < min(preview_length, 512); i++)
        binary |= !preview_text[i];
    if (kind == PROGRAM || binary) {
        char space[16];
        draw_text(x, y, item->name, kinds[kind].color, PREVIEW_BACK);
        draw_text(x, y + 20, kind == PROGRAM ? "A program: Enter runs it in a new terminal" : "Not text:", DIM, PREVIEW_BACK);
        draw_text(x, y + 36, size_text(item->size, space), TEXT, PREVIEW_BACK);
        return;
    }
    if (!preview_length)
        draw_text(x, y, "(empty file)", DIM, PREVIEW_BACK);
    for (int i = 0; i < preview_length && rows > 0; i++, rows--, y += 16) {
        char line[LINE];
        int n = 0;
        for (; i < preview_length && preview_text[i] != '\n'; i++) {
            char c = preview_text[i];
            if (c == '\t') {
                do {
                    if (n < columns)
                        line[n++] = ' ';
                } while (n < columns && n % 4);
            } else if (n < columns) {
                line[n++] = c >= 32 && c < 127 ? c : '.';
            }
        }
        draw_bytes(x, y, line, n, TEXT, PREVIEW_BACK);
    }
}

/* ---- drawing ------------------------------------------------------------------ */

static void draw_icon(int x, int y, int kind)
{
    uint32_t color = kinds[kind].color;
    if (kind == UP || kind == FOLDER) {
        draw_fill(x, y + 3, 6, 2, color);
        draw_fill(x, y + 5, 14, 9, color);
        if (kind == UP) {
            draw_fill(x + 6, y + 7, 2, 6, BACK);
            draw_fill(x + 4, y + 9, 6, 2, BACK);
        }
        return;
    }
    draw_fill(x + 1, y + 1, 9, 14, color);
    draw_fill(x + 3, y + 4, 5, 1, BACK);
    draw_fill(x + 3, y + 7, 5, 1, BACK);
    draw_fill(x + 3, y + 10, 4, 1, BACK);
    draw_fill(x + 7, y + 1, 3, 3, BACK);
}

static void draw_right(int right, int y, const char *text, uint32_t color, uint32_t back)
{
    draw_text(right - (int)strlen(text) * 8, y, text, color, back);
}

static int shows_kind(void) { return list_width() >= 360; }
static int size_right(void) { return list_width() - 8 - (shows_kind() ? 9 * 8 : 0); }

static int is_clip(const char *name)
{
    char path[PATH_SIZE];
    join_path(path, cwd, name);
    return !strcmp(path, clip);
}

static void draw_header(void)
{
    char line[PATH_SIZE], number[12];
    int fit = max((width - 150) / 8, 4), length = (int)strlen(cwd), n = count - (strcmp(cwd, "/") != 0);
    line[0] = '\0';
    if (length > fit)
        append(line, PATH_SIZE, "..");
    append(line, PATH_SIZE, cwd + (length > fit ? length - fit + 2 : 0));
    draw_fill(0, 0, width, 20, BAR);
    draw_text(8, 2, line, FOLDER_COLOR, BAR);
    copy_text(line, PATH_SIZE, num_text(n, number));
    append(line, PATH_SIZE, n == 1 ? " item" : " items");
    draw_right(width - 8, 2, line, DIM, BAR);

    draw_fill(0, 20, width, 20, BACK);
    if (search[0]) {
        copy_text(line, PATH_SIZE, search);
        append(line, PATH_SIZE, "_");
        draw_text(8, 22, "Search:", DIM, BACK);
        draw_text(72, 22, line, TEXT, BACK);
    } else {
        draw_text(28, 22, by_size ? "Name" : "Name v", DIM, BACK);
        draw_right(size_right(), 22, by_size ? "Size v" : "Size", DIM, BACK);
        if (shows_kind())
            draw_text(list_width() - 8 - 7 * 8, 22, "Kind", DIM, BACK);
    }
    draw_fill(0, TOP - 2, list_width(), 1, EDGE);
}

static void draw_list(void)
{
    int w = list_width(), rows = list_rows(), name_columns = max((size_right() - 10 * 8 - 28) / 8, 4);
    for (int row = 0; row < rows; row++) {
        int i = top + row, y = TOP + row * ROW;
        uint32_t back = i == selected && i < shown ? SELECT : BACK;
        draw_fill(0, y, w, ROW, back);
        if (i >= shown)
            continue;
        const struct entry *item = &items[view[i]];
        int kind = kind_of(item);
        char space[16];
        draw_icon(6, y + 1, kind);
        draw_bytes(28, y + 1, item->name, min((int)strlen(item->name), name_columns),
                   clip_cut && is_clip(item->name) ? DIM : item->is_folder ? FOLDER_COLOR : TEXT, back);
        if (!item->is_folder)
            draw_right(size_right(), y + 1, size_text(item->size, space), DIM, back);
        if (shows_kind())
            draw_text(w - 8 - 7 * 8, y + 1, kinds[kind].label, kinds[kind].color, back);
    }
    if (!shown && search[0])
        draw_text(8, TOP + 2, "Nothing matches. Backspace edits, Esc clears.", DIM, BACK);
    int used = TOP + rows * ROW;
    if (!preview || side_preview())
        draw_fill(0, used, w, height - ROW - used, BACK);
}

static void draw_status(void)
{
    static const char *const hints[] = {
        "Enter open  Space preview  type to search  Ctrl+N/D new file/folder  Ctrl+R rename  Del to Trash  Ctrl+C/X/V copy/cut/paste",
        "Enter open  Space preview  type to search  Right-click: more",
        "Enter open  Right-click: more",
    };
    char line[LINE] = "";
    int columns = max((width - 16) / 8, 1), y = height - ROW;
    uint32_t color = TEXT;
    if (mode == NEW_FILE || mode == NEW_FOLDER || mode == RENAME) {
        append(line, LINE, mode == NEW_FILE ? "New file name: " : mode == NEW_FOLDER ? "New folder name: " : "Rename to: ");
        append(line, LINE, input);
        append(line, LINE, "_   (Enter to finish, Esc to cancel)");
    } else if (mode == CONFIRM_DELETE || mode == CONFIRM_DELETE_ALL) {
        color = ERROR;
        append(line, LINE, mode == CONFIRM_DELETE ? "Delete " : "Folder ");
        append(line, LINE, target);
        append(line, LINE, mode == CONFIRM_DELETE ? " forever? y/n"
                                                  : " isn't empty. Delete it and everything in it? y/n");
    } else if (mode == CONFIRM_EMPTY) {
        color = ERROR;
        append(line, LINE, "Delete everything in the Trash forever? y/n");
    } else if (message[0]) {
        color = message_error ? ERROR : GOOD;
        append(line, LINE, message);
    } else {
        int i = 0;
        while (i < 2 && (int)strlen(hints[i]) > columns)
            i++;
        color = DIM;
        append(line, LINE, at_trash() ? "Right-click: put back, delete forever or empty the Trash" : hints[i]);
    }
    draw_fill(0, y, width, ROW, BAR);
    draw_bytes(8, y + 1, line, min((int)strlen(line), columns), color, BAR);
}

enum { MENU_WIDTH = 14 * 8 + 16, MENU_HEIGHT = MENU_ITEMS * ROW + 8 };

static int menu_left(void) { return max(min(menu_x, width - MENU_WIDTH), 0); }
static int menu_top(void) { return max(min(menu_y, height - MENU_HEIGHT), 0); }

static int menu_enabled(int i)
{
    return i == M_TRASH ? !at_trash() || current_name()[0] : i == M_EMPTY ? at_trash() && count > 1
         : i == M_PASTE ? clip[0] != 0 : i == M_NEW_FILE || i == M_NEW_FOLDER ? 1
         : i == M_OPEN ? current() != 0 : current_name()[0] != 0;
}

static void draw_menu(void)
{
    int x = menu_left(), y = menu_top();
    draw_fill(x + 3, y + 3, MENU_WIDTH, MENU_HEIGHT, 0x0A0B0E); /* shadow */
    draw_fill(x, y, MENU_WIDTH, MENU_HEIGHT, DIM);
    draw_fill(x + 1, y + 1, MENU_WIDTH - 2, MENU_HEIGHT - 2, EDGE);
    for (int i = 0; i < MENU_ITEMS; i++) {
        int on = menu_enabled(i), row = y + 4 + i * ROW;
        uint32_t back = i == menu_selected && on ? SELECT : EDGE;
        draw_fill(x + 2, row, MENU_WIDTH - 4, ROW, back);
        const char *label = i == M_TRASH && at_trash() ? "Put back"
                          : i == M_DELETE && in_trash() ? "Delete forever" : menu[i];
        draw_text(x + 10, row + 1, label, on ? TEXT : DIM, back);
    }
}

static void draw(void)
{
    if (!width)
        return;
    keep_in_view();
    draw_header();
    draw_list();
    if (preview)
        draw_preview();
    draw_status();
    if (mode == MENU)
        draw_menu();
}

/* ---- actions --------------------------------------------------------------------- */

static void open_item(void)
{
    const struct entry *item = current();
    char path[PATH_SIZE], line[PATH_SIZE + 8];
    if (!item)
        return;
    int kind = kind_of(item), ok;
    if (item->is_folder) {
        char name[NAME];
        copy_text(name, NAME, item->name);
        open_folder(name);
        return;
    }
    join_path(path, cwd, item->name);
    copy_text(line, sizeof line, kind == PROGRAM ? "" : kind == SCRIPT ? "sh " : kind == PICTURE ? "paint " : "vi ");
    append(line, sizeof line, kind == PROGRAM ? item->name : path);
    if (kind == PROGRAM || kind == SCRIPT) {
        ok = open_terminal(line);
        say(ok ? "Opened " : "No room for another terminal: close one with Alt+Q", ok ? item->name : "",
            ok ? " in a new terminal" : "", !ok);
        return;
    }
    const char *app = kind == PICTURE ? "paint" : "vi";
    if (spawn(line, 1) >= 0) {
        say("Opened ", item->name, " in ", 0);
        append(message, LINE, app);
    } else {
        say("Couldn't start ", app, ": too many programs running", 1);
    }
}

static void start_prompt(int new_mode)
{
    const char *name = current_name();
    if ((new_mode == RENAME || new_mode == CONFIRM_DELETE) && !name[0]) {
        say("Pick a file or folder first", "", "", 1);
        return;
    }
    copy_text(target, NAME, name);
    copy_text(input, NAME, new_mode == RENAME ? name : "");
    message[0] = '\0';
    mode = new_mode;
}

/* A name the shell and spawn can pass around: no spaces or slashes. */
static int good_name(const char *name)
{
    if (!name[0] || !strcmp(name, ".") || !strcmp(name, ".."))
        return 0;
    for (; *name; name++) {
        if (*name <= ' ' || *name > 126 || *name == '/')
            return 0;
    }
    return 1;
}

static void finish_prompt(void)
{
    char path[PATH_SIZE], old[PATH_SIZE];
    struct entry entry;
    int what = mode, code = 0;
    mode = BROWSE;
    if (!good_name(input)) {
        say("Names need 1-31 letters, with no spaces or /", "", "", 1);
        return;
    }
    join_path(path, cwd, input);
    join_path(old, cwd, target);
    if (what == NEW_FOLDER) {
        code = make_folder(path);
    } else if (what == RENAME && !strcmp(old, path)) {
        code = 0;
    } else if (get_info(path, &entry) >= 0) {
        code = EXISTS;
    } else if (what == RENAME) {
        code = rename_path(old, path);
    } else {
        code = file_open(path, WRITE_ONLY | CREATE);
        if (code >= 0)
            file_close(code);
    }
    if (code < 0) {
        say_failed(what == RENAME ? "Can't rename to " : "Can't make ", input, code);
        return;
    }
    say(what == NEW_FILE ? "Made file " : what == NEW_FOLDER ? "Made folder " : "Renamed to ", input, "", 0);
    search[0] = '\0';
    load();
    select_name(input);
}

static int free_name(const char *folder, const char *name, char out[NAME]);
static void take_origin(const char *name, char out[PATH_SIZE]);

static void delete_target(int everything)
{
    char path[PATH_SIZE];
    join_path(path, cwd, target);
    int code = remove_path(path, everything);
    if (code == NOT_EMPTY && !everything) {
        mode = CONFIRM_DELETE_ALL;
        return;
    }
    mode = BROWSE;
    if (code < 0) {
        say_failed("Can't delete ", target, code);
        return;
    }
    say("Deleted ", target, "", 0);
    if (at_trash()) {
        char from[PATH_SIZE];
        take_origin(target, from);
    }
    if (is_clip(target))
        clip[0] = '\0';
    load();
}

/* Finds where `name` in the Trash came from and takes it off the list.
   Something that isn't on it goes to /home. */
static void take_origin(const char *name, char out[PATH_SIZE])
{
    static char list[8192];
    int length = 0, kept = 0, n, file = file_open(TRASH "/" ORIGINS, READ_ONLY);
    join_path(out, "/home", name);
    if (file < 0)
        return;
    while (length < (int)sizeof list && (n = file_read(file, list + length, sizeof list - (size_t)length)) > 0)
        length += n;
    file_close(file);
    for (int at = 0, end; at < length; at = end + 1) {
        for (end = at; end < length && list[end] != '\n'; end++)
            ;
        if (end == length)
            break; /* cut short */
        size_t size = strlen(name);
        list[end] = '\0';
        if (starts_with(list + at, name) && list[at + (int)size] == '\t') {
            copy_text(out, PATH_SIZE, list + at + size + 1);
            continue;
        }
        list[end] = '\n';
        memmove(list + kept, list + at, (size_t)(end + 1 - at));
        kept += end + 1 - at;
    }
    if ((file = file_open(TRASH "/" ORIGINS, WRITE_ONLY | TRUNCATE)) >= 0) {
        file_write(file, list, (size_t)kept);
        file_close(file);
    }
}

static void move_to_trash(const char *name)
{
    char from[PATH_SIZE], to[PATH_SIZE], stored[NAME], what[NAME];
    copy_text(what, NAME, name); /* load changes the list it may point into */
    join_path(from, cwd, what);
    make_folder(TRASH);
    if (!free_name(TRASH, what, stored)) {
        say("The Trash has too many things called ", what, ": empty it first", 1);
        return;
    }
    join_path(to, TRASH, stored);
    int code = rename_path(from, to);
    if (code < 0) {
        say_failed("Can't delete ", what, code);
        return;
    }
    int file = file_open(TRASH "/" ORIGINS, WRITE_ONLY | CREATE | APPEND);
    if (file >= 0) {
        file_write(file, stored, strlen(stored));
        file_write(file, "\t", 1);
        file_write(file, from, strlen(from));
        file_write(file, "\n", 1);
        file_close(file);
    }
    copy_text(last_trashed, NAME, stored);
    if (is_clip(what))
        clip[0] = '\0';
    say("Moved ", what, " to the Trash. Ctrl+Z puts it back", 0);
    load();
}

static void put_back(const char *name)
{
    char from[PATH_SIZE], to[PATH_SIZE], folder[PATH_SIZE], what[NAME], back[NAME];
    struct entry entry;
    copy_text(what, NAME, name);
    join_path(from, TRASH, what);
    if (!what[0] || get_info(from, &entry) < 0) {
        say("Nothing to put back", "", "", 1);
        return;
    }
    take_origin(what, to);
    copy_text(folder, PATH_SIZE, to);
    size_t end = strlen(to) - strlen(base_name(to));
    folder[end > 1 ? end - 1 : 1] = '\0';
    if (!is_folder(folder))
        copy_text(folder, PATH_SIZE, "/home"); /* its folder has gone */
    int code = EXISTS;
    if (free_name(folder, base_name(to), back)) {
        join_path(to, folder, back);
        code = rename_path(from, to);
    }
    last_trashed[0] = '\0';
    if (code < 0)
        say_failed("Can't put back ", what, code);
    else
        say("Put back ", to, "", 0);
    load();
    if (code >= 0 && !strcmp(folder, cwd))
        select_name(back);
}

static void open_trash(void)
{
    make_folder(TRASH);
    copy_text(cwd, PATH_SIZE, TRASH);
    search[0] = '\0';
    selected = top = 0;
    load();
}

static void empty_trash(void)
{
    int code = remove_path(TRASH, 1);
    mode = BROWSE;
    last_trashed[0] = '\0';
    if (starts_with(clip, TRASH "/"))
        clip[0] = '\0';
    if (code < 0)
        say_failed("Can't empty ", "the Trash", code);
    else
        say("Emptied the Trash", "", "", 0);
    open_trash();
}

/* Del: into the Trash, or for good if it is there (or is the Trash). */
static void delete_item(void)
{
    const char *name = current_name();
    char path[PATH_SIZE];
    join_path(path, cwd, name);
    if (!name[0] || in_trash() || !strcmp(path, TRASH))
        start_prompt(CONFIRM_DELETE);
    else
        move_to_trash(name);
}

static void copy_to_clip(int cut)
{
    const char *name = current_name();
    if (!name[0]) {
        say("Pick a file or folder first", "", "", 1);
        return;
    }
    join_path(clip, cwd, name);
    clip_cut = cut;
    say(cut ? "Cut " : "Copied ", name, ": open a folder and press Ctrl+V to paste", 0);
}

/* `name`, or name-copy, name-copy2... if that is taken in `folder`. 0 if all are. */
static int free_name(const char *folder, const char *name, char out[NAME])
{
    char path[PATH_SIZE], end[NAME], number[12];
    struct entry entry;
    int dot = (int)strlen(name);
    for (int i = dot - 1; i > 0; i--) {
        if (name[i] == '.') {
            dot = i;
            break;
        }
    }
    for (int i = 0; i < 10; i++) {
        copy_text(end, NAME, i ? "-copy" : "");
        if (i > 1)
            append(end, NAME, num_text(i, number));
        append(end, NAME, name + dot);
        int room = NAME - (int)strlen(end); /* with the NUL */
        if (room < 2)
            return 0;
        copy_text(out, (size_t)min(room, dot + 1), name);
        append(out, NAME, end);
        join_path(path, folder, out);
        if (get_info(path, &entry) < 0)
            return 1;
    }
    return 0;
}

/* Copies a file, or a folder with everything in it. */
static int copy_any(const char *from, const char *to)
{
    static char buffer[2048];
    struct entry entry;
    int in, out, n = get_info(from, &entry);
    if (n < 0)
        return n;
    if (entry.is_folder && (n = make_folder(to)) < 0)
        return n;
    in = file_open(from, READ_ONLY);
    if (in < 0)
        return in;
    n = 0;
    if (entry.is_folder) {
        while (n >= 0 && folder_next(in, &entry)) {
            char child_from[PATH_SIZE], child_to[PATH_SIZE];
            join_path(child_from, from, entry.name);
            join_path(child_to, to, entry.name);
            n = copy_any(child_from, child_to);
        }
    } else if ((n = out = file_open(to, WRITE_ONLY | CREATE | TRUNCATE)) >= 0) {
        while ((n = file_read(in, buffer, sizeof buffer)) > 0 && (n = file_write(out, buffer, (size_t)n)) > 0)
            ;
        file_close(out);
    }
    file_close(in);
    return n;
}

static void paste(void)
{
    char to[PATH_SIZE], name[NAME], parent[PATH_SIZE], new_name[NAME];
    if (!clip[0]) {
        say("Nothing to paste: copy (Ctrl+C) or cut (Ctrl+X) something first", "", "", 1);
        return;
    }
    size_t length = strlen(clip);
    if (starts_with(cwd, clip) && (!cwd[length] || cwd[length] == '/')) {
        say("Can't put a folder inside itself", "", "", 1);
        return;
    }
    copy_text(name, NAME, base_name(clip));
    copy_text(parent, PATH_SIZE, clip);
    length -= strlen(base_name(clip));
    parent[length > 1 ? length - 1 : 1] = '\0';
    if (clip_cut && !strcmp(parent, cwd)) {
        say(name, " is already in this folder", "", 0);
        return;
    }
    if (!free_name(cwd, name, new_name)) {
        say("Can't paste ", name, ": too many copies already", 1);
        return;
    }
    join_path(to, cwd, new_name);
    int code = clip_cut ? rename_path(clip, to) : copy_any(clip, to);
    if (code < 0) {
        load();
        say_failed(clip_cut ? "Can't move " : "Can't copy ", name, code);
        return;
    }
    say(clip_cut ? "Moved " : "Copied ", name, " here", 0);
    if (strcmp(name, new_name)) {
        append(message, LINE, " as ");
        append(message, LINE, new_name);
    }
    if (clip_cut)
        clip[0] = '\0';
    search[0] = '\0';
    load();
    select_name(new_name);
}

static void pick_from_menu(int i)
{
    mode = BROWSE;
    if (!menu_enabled(i))
        return;
    switch (i) {
    case M_OPEN: open_item(); break;
    case M_PREVIEW: preview = 1; break;
    case M_RENAME: start_prompt(RENAME); break;
    case M_DELETE: delete_item(); break;
    case M_COPY: case M_CUT: copy_to_clip(i == M_CUT); break;
    case M_PASTE: paste(); break;
    case M_NEW_FILE: start_prompt(NEW_FILE); break;
    case M_NEW_FOLDER: start_prompt(NEW_FOLDER); break;
    case M_TRASH:
        if (at_trash())
            put_back(current_name());
        else
            open_trash();
        break;
    case M_EMPTY: start_prompt(CONFIRM_EMPTY); break;
    }
}

/* ---- input --------------------------------------------------------------------------- */

static void type_into(char text[NAME], int k)
{
    char letter[2] = { (char)k, '\0' };
    size_t n = strlen(text);
    if (k == BACKSPACE && n)
        text[n - 1] = '\0';
    else if (k >= 32 && k < 127)
        append(text, NAME, letter);
}

static void prompt_key(int k)
{
    if (mode == MENU) {
        if (k == ESC)
            mode = BROWSE;
        else if (k == KEY_UP || k == KEY_DOWN)
            menu_selected = (menu_selected + (k == KEY_UP ? MENU_ITEMS - 1 : 1)) % MENU_ITEMS;
        else if (k == ENTER)
            pick_from_menu(menu_selected);
    } else if (mode == CONFIRM_DELETE || mode == CONFIRM_DELETE_ALL || mode == CONFIRM_EMPTY) {
        if (lower(k) == 'y') {
            if (mode == CONFIRM_EMPTY)
                empty_trash();
            else
                delete_target(mode == CONFIRM_DELETE_ALL);
        } else {
            mode = BROWSE;
            say("Kept it", "", "", 0);
        }
    } else if (k == ESC) {
        mode = BROWSE;
    } else if (k == ENTER) {
        finish_prompt();
    } else {
        type_into(input, k);
    }
}

static void press(int k)
{
    int page = max(list_rows() - 1, 1), at_root = !strcmp(cwd, "/");
    if (mode != BROWSE) {
        prompt_key(k);
        return;
    }
    message[0] = '\0';
    switch (k) {
    case KEY_UP: selected--; break; /* keep_in_view limits these */
    case KEY_DOWN: selected++; break;
    case KEY_PAGE_UP: selected -= page; break;
    case KEY_PAGE_DOWN: selected += page; break;
    case KEY_HOME: selected = 0; break;
    case KEY_END: selected = shown; break;
    case ENTER: open_item(); break;
    case KEY_RIGHT:
        if (current() && current()->is_folder)
            open_item();
        break;
    case KEY_LEFT:
        if (!at_root)
            open_folder("..");
        break;
    case BACKSPACE:
        if (search[0]) {
            type_into(search, k);
            filter();
        } else if (!at_root) {
            open_folder("..");
        }
        break;
    case ESC:
        if (!search[0])
            preview = 0;
        search[0] = '\0';
        filter();
        break;
    case KEY_DELETE: delete_item(); break;
    case CTRL('Z'): put_back(last_trashed); break;
    case CTRL('T'): open_trash(); break;
    case CTRL('C'): case CTRL('X'): copy_to_clip(k == CTRL('X')); break;
    case CTRL('V'): paste(); break;
    case CTRL('N'): start_prompt(NEW_FILE); break;
    case CTRL('D'): start_prompt(NEW_FOLDER); break;
    case CTRL('R'): start_prompt(RENAME); break;
    case CTRL('L'): load(); break;
    case CTRL('S'):
        by_size = !by_size;
        filter();
        say(by_size ? "Sorted by size" : "Sorted by name", "", "", 0);
        break;
    default:
        if (k == ' ' && !search[0]) {
            preview = !preview;
        } else if (k >= 32 && k < 127) {
            type_into(search, k);
            selected = top = 0;
            filter();
            /* prefer a name that starts with it */
            for (int i = 0; i < shown; i++) {
                const char *a = items[view[i]].name, *b = search;
                while (*b && lower(*a) == lower(*b)) {
                    a++;
                    b++;
                }
                if (!*b) {
                    selected = i;
                    break;
                }
            }
        }
    }
    keep_in_view();
}

static void click(int x, int y, uint32_t buttons)
{
    if (mode == MENU) {
        int row = y - menu_top() - 4;
        mode = BROWSE;
        x -= menu_left();
        if (x >= 0 && x < MENU_WIDTH && row >= 0 && row / ROW < MENU_ITEMS)
            pick_from_menu(row / ROW);
        return;
    }
    if (mode != BROWSE)
        return; /* finish the prompt first */
    message[0] = '\0';
    if (y >= 20 && y < TOP && !search[0] && x < list_width()) {
        by_size = x > size_right() - 10 * 8 && x <= size_right() + 8; /* the column header sorts */
        filter();
        return;
    }
    int row = -1;
    if (x < list_width() && y >= TOP && (y - TOP) / ROW < list_rows() && top + (y - TOP) / ROW < shown)
        selected = row = top + (y - TOP) / ROW;
    if (buttons & 2) {
        mode = MENU;
        menu_x = x;
        menu_y = y;
        menu_selected = 0;
        return;
    }
    if (row < 0)
        return;
    uint32_t now = time_ms();
    if (row == last_click_row && now - last_click < 500) {
        last_click_row = -1;
        open_item();
        return;
    }
    last_click = now;
    last_click_row = row;
}

int main(int argc, char **argv)
{
    char here[PATH_SIZE];
    struct event e;
    current_folder(here);
    join_path(cwd, here, argc > 1 ? argv[1] : "");
    for (size_t n = strlen(cwd); n > 1 && cwd[n - 1] == '/';)
        cwd[--n] = '\0';
    if (!is_folder(cwd)) {
        eprint("files: no such folder: ");
        eprint(cwd);
        eprint("\n");
        return 1;
    }
    if (!window_open()) {
        eprint("files: needs the desktop (and a free tile); try ls or tree instead\n");
        return 1;
    }
    load();
    for (;;) {
        if (!window_event(&e, 2000)) {
            /* something else may have changed the folder: look again */
            uint32_t old = signature;
            int old_count = count;
            load();
            if (signature != old || count != old_count)
                draw();
            continue;
        }
        if (e.kind == EVENT_CLOSE)
            break;
        if (e.kind == EVENT_REDRAW) {
            width = e.x;
            height = e.y;
        } else if (e.kind == EVENT_KEY) {
            press(e.key);
        } else if (e.kind == EVENT_MOUSE_DOWN) {
            click(e.x, e.y, e.buttons);
        } else {
            continue;
        }
        draw();
    }
    window_close();
    return 0;
}
