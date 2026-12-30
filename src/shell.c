#include "shell.h"
#include "commands.h"
#include "ai.h"
#include "console.h"
#include "fs.h"
#include "heap.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "pipe.h"
#include "process.h"
#include "desktop.h"
#include "serial.h"

enum {
    LINE_MAX = 128, ARG_MAX = 16, HISTORY = 16, MAX_MATCHES = 64,
    PROMPT_COLOR = 0x0A, PATH_COLOR = 0x0B,
    MAX_VARS = 16, VAR_NAME = 16, VAR_VALUE = 64,
};

/* Each terminal runs its own shell, so the shell's state lives in its
   terminal; the names below read like plain variables. */
struct shell_state {
    struct fs_node *cwd;
    char history[HISTORY][LINE_MAX];
    unsigned history_total;          /* commands ever entered */
    struct { char name[VAR_NAME]; char value[VAR_VALUE]; } vars[MAX_VARS];
    int builtin_status, last_status; /* $? */
    int script_argc, script_depth, script_exit;
    char **script_argv;              /* $0..$9 inside a script */
};

static struct shell_state *state(void)
{
    return console_terminal()->shell;
}

#define history (state()->history)
#define history_total (state()->history_total)
#define vars (state()->vars)
#define builtin_status (state()->builtin_status)
#define last_status (state()->last_status)
#define script_argc (state()->script_argc)
#define script_argv (state()->script_argv)
#define script_depth (state()->script_depth)
#define script_exit (state()->script_exit)

struct fs_node **shell_cwd_slot(void)
{
    return &state()->cwd;
}

static unsigned screen_width(void)
{
    unsigned columns, rows;
    console_size(&columns, &rows);
    return columns;
}

/* ---- history ---------------------------------------------------------- */

unsigned shell_history_size(void)
{
    return history_total < HISTORY ? history_total : HISTORY;
}

unsigned shell_history_first_number(void)
{
    return history_total - shell_history_size() + 1;
}

const char *shell_history_get(unsigned index)
{
    return history[(history_total - shell_history_size() + index) % HISTORY];
}

static void history_add(const char *line)
{
    if (history_total && !strcmp(shell_history_get(shell_history_size() - 1), line))
        return;
    strlcopy(history[history_total % HISTORY], line, LINE_MAX);
    ++history_total;
}

/* ---- prompt and line editor ------------------------------------------- */

static void print_prompt(void)
{
    char path[FS_PATH_MAX];
    fs_path(shell_cwd, path, sizeof path);
    const char *shown = path;
    size_t length = strlen(path);
    if (length > 40)
        shown = path + length - 37;

    uint8_t saved = console_get_color();
    console_set_color(PROMPT_COLOR);
    console_write("yiadom:");
    console_set_color(PATH_COLOR);
    if (shown != path)
        console_write("...");
    console_write(shown);
    console_set_color(PROMPT_COLOR);
    console_write("> ");
    console_set_color(saved);
}

struct editor {
    char *line;
    unsigned length, cursor, max, base;
    unsigned drawn;       /* cells drawn after base, hint included */
    unsigned hint_length; /* the AI's guess, shown in grey after the line */
    char hint[LINE_MAX];
};

enum { HINT_COLOR = 0x08 };

static void redraw(struct editor *e, unsigned old_length)
{
    (void)old_length;
    char text[MAX_COLUMNS + 1];
    unsigned n = 0;
    for (unsigned i = 0; i < e->length && n < screen_width(); ++i)
        text[n++] = e->line[i];
    text[n] = 0;
    console_draw(e->base, text, e->base + e->cursor);

    unsigned hint = 0;
    if (e->cursor == e->length && e->max > e->length)
        hint = ai_suggest(e->line, e->length, e->hint, e->max - e->length + 1);
    e->hint[hint] = 0;
    e->hint_length = hint;
    console_draw_color(e->base + e->length, e->hint, HINT_COLOR);

    unsigned end = e->length + hint;
    n = 0;
    for (unsigned i = end; i < e->drawn && n < MAX_COLUMNS; ++i)
        text[n++] = ' ';
    text[n] = 0;
    console_draw_color(e->base + end, text, console_get_color());
    e->drawn = end;
}

/* Takes the grey guess off the screen, as the line is finished. */
static void clear_hint(struct editor *e)
{
    char spaces[MAX_COLUMNS + 1];
    unsigned n = 0;
    for (unsigned i = e->length; i < e->drawn && n < MAX_COLUMNS; ++i)
        spaces[n++] = ' ';
    spaces[n] = 0;
    console_draw_color(e->base + e->length, spaces, console_get_color());
    e->drawn = e->length;
    e->hint_length = 0;
}

static void replace_line(struct editor *e, const char *text)
{
    unsigned old = e->length;
    strlcopy(e->line, text, e->max + 1);
    e->length = e->cursor = (unsigned)strlen(e->line);
    redraw(e, old);
}

static void insert_text(struct editor *e, const char *text, unsigned count)
{
    if (e->length + count > e->max)
        count = e->max - e->length;
    if (!count)
        return;
    memmove(e->line + e->cursor + count, e->line + e->cursor, e->length - e->cursor);
    memcpy(e->line + e->cursor, text, count);
    e->length += count;
    e->cursor += count;
    redraw(e, e->length - count);
}

static void delete_at(struct editor *e, unsigned at)
{
    memmove(e->line + at, e->line + at + 1, e->length - at - 1);
    --e->length;
    redraw(e, e->length + 1);
}

/* Prints the prompt again with the current text, after output such as a
   list of completions. */
static void reprint(struct editor *e)
{
    print_prompt();
    e->drawn = 0;
    e->base = console_column();
    e->max = screen_width() - 1 - e->base;
    if (e->max > LINE_MAX - 1)
        e->max = LINE_MAX - 1;
    if (e->length > e->max)
        e->length = e->max;
    if (e->cursor > e->length)
        e->cursor = e->length;
    redraw(e, 0);
}

/* ---- tab completion --------------------------------------------------- */

struct matches {
    char names[MAX_MATCHES][FS_NAME_MAX + 1];
    unsigned count;
};

static void add_match(struct matches *m, const char *name, int folder)
{
    if (m->count == MAX_MATCHES)
        return;
    strlcopy(m->names[m->count], name, FS_NAME_MAX);
    if (folder) {
        size_t n = strlen(m->names[m->count]);
        m->names[m->count][n] = '/';
        m->names[m->count][n + 1] = 0;
    }
    ++m->count;
}

static void complete(struct editor *e)
{
    unsigned start = e->cursor;
    while (start > 0 && e->line[start - 1] != ' ')
        --start;
    int first_word = 1;
    for (unsigned i = 0; i < start; ++i)
        if (e->line[i] != ' ')
            first_word = 0;

    char word[LINE_MAX];
    memcpy(word, e->line + start, e->cursor - start);
    word[e->cursor - start] = 0;

    static struct matches m; /* large: keep it off the task stack */
    m.count = 0;
    const char *prefix = word;

    if (first_word) {
        for (unsigned i = 0; i < shell_command_count; ++i)
            if (!strncmp(shell_commands[i].name, word, strlen(word)))
                add_match(&m, shell_commands[i].name, 0);
        struct fs_node *bin = fs_lookup(shell_cwd, "/bin");
        for (struct fs_node *c = bin ? bin->children : 0; c; c = c->next)
            if (!c->is_dir && !strncmp(c->name, word, strlen(word)))
                add_match(&m, c->name, 0);
    } else {
        char *slash = 0;
        for (char *p = word; *p; ++p)
            if (*p == '/')
                slash = p;
        struct fs_node *dir;
        if (slash) {
            char saved = slash[1];
            slash[1] = 0;
            dir = fs_lookup(shell_cwd, word);
            slash[1] = saved;
            prefix = slash + 1;
        } else {
            dir = shell_cwd;
        }
        if (dir && dir->is_dir)
            for (struct fs_node *c = dir->children; c; c = c->next)
                if (!strncmp(c->name, prefix, strlen(prefix)))
                    add_match(&m, c->name, c->is_dir);
    }
    if (!m.count)
        return;

    /* Extend the word by the prefix that all matches share. */
    unsigned typed = (unsigned)strlen(prefix);
    unsigned common = (unsigned)strlen(m.names[0]);
    for (unsigned i = 1; i < m.count; ++i) {
        unsigned n = 0;
        while (n < common && m.names[i][n] == m.names[0][n])
            ++n;
        common = n;
    }
    if (common > typed) {
        insert_text(e, m.names[0] + typed, common - typed);
        if (m.count == 1 && m.names[0][common - 1] != '/')
            insert_text(e, " ", 1);
        return;
    }
    if (m.count == 1) {
        if (m.names[0][common - 1] != '/')
            insert_text(e, " ", 1);
        return;
    }

    console_putc('\n');
    for (unsigned i = 0; i < m.count; ++i)
        kprintf("%-19s%s", m.names[i], (i % 4 == 3 || i + 1 == m.count) ? "\n" : " ");
    reprint(e);
}

static int news_or_closing(void)
{
    return process_has_news() || console_closing();
}

static void read_line(char *line)
{
    struct editor e;
    e.line = line;
    e.length = e.cursor = 0;
    e.drawn = e.hint_length = 0;
    line[0] = 0;
    reprint(&e);

    uint32_t seen = console_output_count();
    unsigned browse = shell_history_size(); /* == size means the new line */
    char draft[LINE_MAX];
    draft[0] = 0;

    for (;;) {
        int key = keyboard_getkey_or(news_or_closing);
        if (console_closing())
            return;
        if (key < 0) {
            /* A background program ended or wants the keyboard. Unless
               something already printed below the prompt, finish its line. */
            if (console_output_count() == seen)
                console_set_column(e.base + e.length);
            if (console_column())
                console_putc('\n');
            process_report();
            reprint(&e);
            seen = console_output_count();
            continue;
        }
        if (console_output_count() != seen) {
            /* Another task printed while we waited: start a fresh prompt
               below its output. */
            if (console_column())
                console_putc('\n');
            reprint(&e);
        }
        if (key == '\n') {
            clear_hint(&e);
            console_set_column(e.base + e.length);
                    for (unsigned i = 0; i < e.length; ++i)
                serial_putc(line[i]);
            console_putc('\n');
            line[e.length] = 0;
            return;
        }
        switch (key) {
        case '\b':
            if (e.cursor) {
                --e.cursor;
                delete_at(&e, e.cursor);
            }
            break;
        case KEY_DELETE:
            if (e.cursor < e.length)
                delete_at(&e, e.cursor);
            break;
        case KEY_LEFT:
            if (e.cursor)
                console_set_column(e.base + --e.cursor);
            break;
        case KEY_RIGHT: /* at the end: take the AI's guess */
            if (e.cursor < e.length)
                console_set_column(e.base + ++e.cursor);
            else if (e.hint_length) {
                char taken[LINE_MAX];
                strlcopy(taken, e.hint, sizeof taken);
                insert_text(&e, taken, (unsigned)strlen(taken));
            }
            break;
        case KEY_HOME:
        case 1: /* Ctrl+A */
            e.cursor = 0;
            console_set_column(e.base);
            break;
        case KEY_END:
        case 5: /* Ctrl+E */
            e.cursor = e.length;
            console_set_column(e.base + e.cursor);
            break;
        case KEY_UP:
        case KEY_DOWN: {
            unsigned size = shell_history_size();
            if (browse == size) {
                line[e.length] = 0;
                strlcopy(draft, line, sizeof draft);
            }
            if (key == KEY_UP && browse > 0)
                --browse;
            else if (key == KEY_DOWN && browse < size)
                ++browse;
            else
                break;
            replace_line(&e, browse == size ? draft : shell_history_get(browse));
            break;
        }
        case '\t':
            line[e.length] = 0;
            complete(&e);
            break;
        case 21: /* Ctrl+U: erase the line */
            replace_line(&e, "");
            break;
        case 12: /* Ctrl+L: clear the screen, keep the line */
            console_clear();
                    reprint(&e);
                    break;
        case 3: /* Ctrl+C: abandon the line */
            clear_hint(&e);
            console_set_column(e.base + e.length);
                    for (unsigned i = 0; i < e.length; ++i)
                serial_putc(line[i]);
            console_write("^C\n");
            line[0] = 0;
            return;
        default:
            if (key >= ' ' && key < 127) {
                char c = (char)key;
                insert_text(&e, &c, 1);
            }
            break;
        }
        seen = console_output_count();
    }
}

/* ---- parsing: quotes, pipes and redirection ---------------------------- */

enum { MAX_STAGES = 6 };

/* A single quote groups words only where a word begins: don't stays as is. */
static int opens_quote(const char *line, const char *c)
{
    return c == line || strchr(" <>&|", c[-1]);
}

struct stage {
    int argc;
    char *argv[ARG_MAX];
    const struct command *command; /* a built-in, or 0 for a program */
};

struct parsed {
    struct stage stages[MAX_STAGES]; /* a | b | c */
    int count;
    char *input;    /* file after <, or 0 */
    char *redirect; /* file after > or >>, or 0 */
    int append;
    int background; /* ends with & */
};

/* Splits `line` into commands joined by | and their words, in `storage`.
   Double quotes group words, and so do single quotes that begin a word
   (don't is one word); a backslash escapes the next character,
   < file feeds the first command, > or >> file takes the last one's
   output, and a final & runs the line in the background. */
static const char *parse(const char *line, char *storage, struct parsed *p)
{
    memset(p, 0, sizeof *p);
    p->count = 1;
    char *out = storage;
    char **expect = 0; /* the next word is the file for < or > */

    for (const char *c = line;;) {
        struct stage *s = &p->stages[p->count - 1];
        while (*c == ' ')
            ++c;
        if (!*c)
            break;
        if (p->background)
            return "& must come at the end";
        if (expect && (*c == '&' || *c == '|' || *c == '<' || *c == '>'))
            return "missing file name after < or >";
        if (*c == '&') {
            p->background = 1;
            ++c;
        } else if (*c == '|') {
            if (!s->argc)
                return "missing command before |";
            if (p->redirect)
                return "> goes after the last command";
            if (p->count == MAX_STAGES)
                return "too many | (at most 6 commands)";
            ++p->count;
            ++c;
        } else if (*c == '<') {
            if (p->count > 1)
                return "< goes with the first command";
            if (p->input)
                return "only one < is allowed";
            expect = &p->input;
            ++c;
        } else if (*c == '>') {
            if (p->redirect)
                return "only one > or >> is allowed";
            p->append = c[1] == '>';
            c += p->append ? 2 : 1;
            expect = &p->redirect;
        } else {
            char *word = out;
            char quoted = 0;
            while (*c && (quoted || !strchr(" <>&|", *c))) {
                if (quoted ? *c == quoted : *c == '"' || (*c == '\'' && opens_quote(line, c)))
                    quoted = quoted ? 0 : *c;
                else if (quoted == '\'')
                    *out++ = *c;
                else if (*c == '\\' && c[1])
                    *out++ = *++c;
                else
                    *out++ = *c;
                ++c;
            }
            if (quoted)
                return "missing closing quote";
            *out++ = 0;
            if (expect) {
                *expect = word;
                expect = 0;
            } else if (s->argc < ARG_MAX) {
                s->argv[s->argc++] = word;
            } else {
                return "too many arguments";
            }
        }
    }
    if (expect)
        return "missing file name after < or >";
    if (p->count > 1 && !p->stages[p->count - 1].argc)
        return "missing command after |";
    return 0;
}

/* ---- output capture for built-ins in pipes and > ------------------------ */

struct capture {
    char *data;
    uint32_t length, capacity;
    int failed;
};

static void capture_char(char c, void *context)
{
    struct capture *cap = context;
    if (cap->failed)
        return;
    if (cap->length == cap->capacity) {
        uint32_t capacity = cap->capacity ? cap->capacity * 2 : 256;
        char *grown = kmalloc(capacity);
        if (!grown) {
            cap->failed = 1;
            return;
        }
        if (cap->length)
            memcpy(grown, cap->data, cap->length);
        kfree(cap->data);
        cap->data = grown;
        cap->capacity = capacity;
    }
    cap->data[cap->length++] = c;
}

static void save_output(const char *name, int append, const struct capture *cap)
{
    struct fs_node *file = fs_lookup(shell_cwd, name);
    int result = FS_OK;
    if (!file)
        result = fs_create(shell_cwd, name, 0, &file);
    if (result == FS_OK)
        result = file->is_dir ? FS_IS_DIR : fs_write(file, cap->data, cap->length, append);
    if (cap->failed)
        result = FS_NO_MEMORY;
    if (result != FS_OK)
        kprintf("%s: %s\n", name, fs_error(result));
}

/* ---- running command lines -------------------------------------------- */

static void start_error(int code, const char *name, const char *redirect)
{
    if (code == PROCESS_BAD_FILE)
        kprintf("%s: not a Yiadom program (expected a 32-bit ELF executable)\n", name);
    else if (code == PROCESS_NO_MEMORY)
        kprintf("%s: not enough memory to start\n", name);
    else if (code == PROCESS_TOO_MANY)
        kprintf("%s: too many programs running (see 'jobs')\n", name);
    else if (code == PROCESS_BAD_OUTPUT)
        kprintf("%s: cannot write to that file\n", redirect);
    else
        kprintf("%s: command not found (type 'help')\n", name);
}

/* The shell's own ends of the pipes: it feeds programs from built-ins and
   collects their output for built-ins. pipes[i] joins stage i to i+1. */
struct ends {
    struct pipe *pipes[MAX_STAGES];
    uint8_t reading[MAX_STAGES], writing[MAX_STAGES];
};

static void let_go(struct ends *e, int i, int writer)
{
    uint8_t *held = writer ? &e->writing[i] : &e->reading[i];
    if (*held) {
        *held = 0;
        pipe_close(e->pipes[i], writer);
    }
}

static void let_go_all(struct ends *e)
{
    for (int i = 0; i < MAX_STAGES; ++i) {
        let_go(e, i, 0);
        let_go(e, i, 1);
    }
}

/* Reads a pipe to its end. */
static void drain(struct pipe *pipe, struct capture *cap)
{
    char chunk[128];
    int32_t n;
    while ((n = pipe_read(pipe, chunk, sizeof chunk)) > 0)
        for (int32_t i = 0; i < n; ++i)
            capture_char(chunk[i], cap);
    if (pipe_failed(pipe))
        cap->failed = 1;
}

/* What the last built-in reported (sh and exit set it). */

/* Runs a parsed line; returns its status: the last program's exit code,
   or the built-in's. */
static int run_parsed(struct parsed *p, const struct fs_node *input)
{
    int last = p->count - 1, programs = 0;
    for (int i = 0; i < p->count; ++i)
        programs += !p->stages[i].command;
    uint32_t group = programs ? process_group_new() : 0;

    /* Pipes wherever a program is on either side. The shell holds both
       ends of each while the programs are added, so none closes early. */
    struct ends e;
    memset(&e, 0, sizeof e);
    struct pipe *first = 0; /* < file for a program */
    int ok = 1;
    for (int i = 0; i < last && ok; ++i) {
        if (p->stages[i].command && p->stages[i + 1].command)
            continue;
        /* A pipe into the shell must never fill: the shell reads it last. */
        e.pipes[i] = pipe_new(p->stages[i + 1].command ? 0 : PIPE_SIZE);
        ok = e.pipes[i] != 0;
        if (ok) {
            pipe_open(e.pipes[i], 0);
            pipe_open(e.pipes[i], 1);
            e.reading[i] = e.writing[i] = 1;
        }
    }
    if (ok && input && !p->stages[0].command) {
        first = pipe_from(input->data, input->size);
        ok = first != 0;
        if (ok)
            pipe_open(first, 0);
    }
    if (!ok)
        kprintf("not enough memory for the pipes\n");

    for (int i = 0; i < p->count && ok; ++i) {
        struct stage *s = &p->stages[i];
        if (s->command)
            continue;
        int code = process_add(group, shell_cwd, s->argc, s->argv, i ? e.pipes[i - 1] : first,
                               i < last ? e.pipes[i] : 0, i == last ? p->redirect : 0, p->append);
        if (code) {
            start_error(code, s->argv[0], p->redirect);
            ok = 0;
        }
    }
    if (!ok) {
        if (group)
            process_group_cancel(group);
        let_go_all(&e);
        pipe_close(first, 0);
        return 126;
    }

    /* Keep only the ends a built-in uses: reading what a program sends
       it, writing what it sends a program. */
    pipe_close(first, 0);
    for (int i = 0; i < last; ++i) {
        if (!p->stages[i + 1].command)
            let_go(&e, i, 0);
        if (!p->stages[i].command)
            let_go(&e, i, 1);
    }
    if (group)
        process_group_start(group, p->background);
    if (p->background)
        return 0;

    int status = 0;
    struct capture in = {0, 0, 0, 0}, out = {0, 0, 0, 0};
    for (int i = 0; i < p->count; ++i) {
        struct stage *s = &p->stages[i];
        if (!s->command)
            continue;
        if (group && process_group_interrupted(group))
            break;
        /* Its input: the < file, a program's output, or the built-in before. */
        kfree(in.data);
        memset(&in, 0, sizeof in);
        if (i && !p->stages[i - 1].command) {
            drain(e.pipes[i - 1], &in);
            let_go(&e, i - 1, 0);
            if (group && process_group_interrupted(group))
                break;
        } else if (i) {
            in = out;
            memset(&out, 0, sizeof out);
        }

        builtin_status = 0;
        if (i == last && !p->redirect) {
            s->command->run(s->argc, s->argv);
        } else {
            /* Capture it, and the programs it starts (sh); put back any
               capture this line itself runs inside. */
            console_capture_fn outer;
            void *outer_context;
            console_capture_get(&outer, &outer_context);
            uint32_t from = process_capture_from(process_next_group());
            console_capture(capture_char, &out);
            s->command->run(s->argc, s->argv);
            console_capture(outer, outer_context);
            process_capture_from(from);
        }
        status = builtin_status;
        if (i == last && p->redirect)
            save_output(p->redirect, p->append, &out);
        if (i < last && !p->stages[i + 1].command) {
            pipe_write(e.pipes[i], out.data, out.length);
            let_go(&e, i, 1);
            kfree(out.data);
            memset(&out, 0, sizeof out);
        }
    }
    kfree(in.data);
    kfree(out.data);
    let_go_all(&e); /* after Ctrl+C: the ends nobody got to */
    if (group) {
        int code = process_group_wait(group);
        if (!p->stages[last].command)
            status = code;
    }
    return status;
}

/* ---- variables --------------------------------------------------------- */

enum { EXPANDED_MAX = 256 };

static int name_char(char c, int first)
{
    return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (!first && c >= '0' && c <= '9');
}

static int find_var(const char *name, size_t length)
{
    for (int i = 0; i < MAX_VARS; ++i)
        if (vars[i].name[0] && strlen(vars[i].name) == length && !strncmp(vars[i].name, name, length))
            return i;
    return -1;
}

/* Replaces $name, $0..$9 and $? in `in`, except inside single quotes. 0 if the result doesn't fit. */
static int expand(const char *in, char *out, size_t size)
{
    size_t n = 0;
    char number[12], quoted = 0;
    for (const char *c = in; *c;) {
        const char *value;
        if (quoted ? *c == quoted : *c == '"' || (*c == '\'' && opens_quote(in, c)))
            quoted = quoted ? 0 : *c;
        if (quoted == '\'') {
            if (n + 1 >= size)
                return 0;
            out[n++] = *c++;
            continue;
        }
        if (*c == '\\' && c[1]) { /* keep escapes for the parser: \$ stays */
            if (n + 2 >= size)
                return 0;
            out[n++] = *c++;
            out[n++] = *c++;
            continue;
        }
        if (*c == '$' && c[1] == '?') {
            ksnprintf(number, sizeof number, "%d", last_status);
            value = number;
            c += 2;
        } else if (*c == '$' && c[1] >= '0' && c[1] <= '9') {
            int i = c[1] - '0';
            value = i < script_argc ? script_argv[i] : "";
            c += 2;
        } else if (*c == '$' && name_char(c[1], 1)) {
            const char *start = ++c;
            while (name_char(*c, 0))
                ++c;
            int i = find_var(start, (size_t)(c - start));
            value = i < 0 ? "" : vars[i].value;
        } else {
            if (n + 1 >= size)
                return 0;
            out[n++] = *c++;
            continue;
        }
        size_t length = strlen(value);
        if (n + length >= size)
            return 0;
        memcpy(out + n, value, length);
        n += length;
    }
    out[n] = 0;
    return 1;
}

void shell_cmd_set(int argc, char **argv)
{
    if (argc < 2) {
        for (int i = 0; i < MAX_VARS; ++i)
            if (vars[i].name[0])
                kprintf("%s=%s\n", vars[i].name, vars[i].value);
        return;
    }
    const char *name = argv[1];
    size_t length = strlen(name);
    int valid = length < VAR_NAME && name_char(name[0], 1);
    for (size_t i = 1; i < length; ++i)
        valid &= name_char(name[i], 0);
    if (!valid) {
        kprintf("set: %s: names are letters, digits and _ (up to 15)\n", name);
        builtin_status = 1;
        return;
    }
    int slot = find_var(name, length);
    if (argc == 2) { /* set name: forget it */
        if (slot >= 0)
            vars[slot].name[0] = 0;
        return;
    }
    for (int i = 0; slot < 0 && i < MAX_VARS; ++i)
        if (!vars[i].name[0])
            slot = i;
    if (slot < 0) {
        kprintf("set: no room for more variables (at most %d)\n", MAX_VARS);
        builtin_status = 1;
        return;
    }
    strlcopy(vars[slot].name, name, VAR_NAME);
    vars[slot].value[0] = 0;
    for (int i = 2; i < argc; ++i) {
        if (i > 2)
            strlcat(vars[slot].value, " ", VAR_VALUE);
        strlcat(vars[slot].value, argv[i], VAR_VALUE);
    }
}

/* ---- "did you mean" ---------------------------------------------------- */

/* How many letters to add, drop, change or swap to turn a into b. */
static int distance(const char *a, const char *b)
{
    uint8_t rows[3][FS_NAME_MAX + 1];
    int n = (int)strlen(b);
    for (int j = 0; j <= n; ++j)
        rows[0][j] = (uint8_t)j;
    int i = 1;
    for (; a[i - 1]; ++i) {
        uint8_t *now = rows[i % 3], *last = rows[(i + 2) % 3], *before = rows[(i + 1) % 3];
        now[0] = (uint8_t)i;
        for (int j = 1; j <= n; ++j) {
            int best = last[j - 1] + (a[i - 1] != b[j - 1]);
            if (last[j] + 1 < best)
                best = last[j] + 1;
            if (now[j - 1] + 1 < best)
                best = now[j - 1] + 1;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1] && before[j - 2] + 1 < best)
                best = before[j - 2] + 1;
            now[j] = (uint8_t)best;
        }
    }
    return rows[(i - 1) % 3][n];
}

/* The command someone who typed `name` probably wanted, or 0. */
static const char *closest_command(const char *name)
{
    /* what other systems call them */
    static const char *const known[][2] = {
        {"dir", "ls"}, {"sl", "ls"}, {"copy", "cp"}, {"move", "mv"}, {"ren", "mv"}, {"del", "rm"}, {"erase", "rm"},
        {"rmdir", "rm"}, {"md", "mkdir"}, {"type", "cat"}, {"more", "cat"}, {"less", "cat"}, {"cls", "clear"},
        {"edit", "vi"}, {"nano", "vi"}, {"vim", "vi"}, {"notepad", "vi"}, {"man", "help"}, {"quit", "exit"},
        {"logout", "exit"}, {"curl", "fetch"}, {"wget", "fetch"}, {"ipconfig", "net"}, {"ifconfig", "net"},
        {"time", "date"}, {"top", "ps"}, {"free", "mem"}, {"explorer", "files"}, {"restart", "reboot"},
        {"poweroff", "shutdown"},
    };
    for (unsigned i = 0; i < sizeof known / sizeof known[0]; ++i)
        if (!strcmp(known[i][0], name))
            return known[i][1];
    size_t length = strlen(name);
    if (length < 2 || length >= FS_NAME_MAX)
        return 0;
    const char *found = 0;
    int best = length < 5 ? 2 : 3; /* must be closer than this */
    for (unsigned i = 0; i < shell_command_count; ++i) {
        int d = distance(name, shell_commands[i].name);
        if (d < best)
            best = d, found = shell_commands[i].name;
    }
    struct fs_node *bin = fs_lookup(0, "/bin");
    for (struct fs_node *c = bin ? bin->children : 0; c; c = c->next) {
        int d = distance(name, c->name);
        if (d < best)
            best = d, found = c->name;
    }
    return found;
}

/* ---- running a line ---------------------------------------------------- */

static int run_line(const char *raw)
{
    char line[EXPANDED_MAX];
    char storage[EXPANDED_MAX * 2]; /* not static: scripts run lines inside lines */
    struct parsed p;
    if (!expand(raw, line, sizeof line)) {
        kprintf("line too long after replacing $ variables\n");
        return 2;
    }
    const char *error = parse(line, storage, &p);
    if (error) {
        kprintf("%s\n", error);
        return 2;
    }
    if (!p.stages[0].argc) {
        if (p.input || p.redirect || p.background) {
            kprintf("missing command\n");
            return 2;
        }
        return last_status;
    }

    int builtins = 0;
    for (int i = 0; i < p.count; ++i) {
        struct stage *s = &p.stages[i];
        for (unsigned j = 0; j < shell_command_count; ++j)
            if (!strcmp(s->argv[0], shell_commands[j].name))
                s->command = &shell_commands[j];
        if (!s->command && !process_find(shell_cwd, s->argv[0])) {
            const char *guess = closest_command(s->argv[0]);
            if (guess)
                kprintf("%s: command not found. Did you mean '%s'?\n", s->argv[0], guess);
            else
                kprintf("%s: command not found (type 'help')\n", s->argv[0]);
            return 127;
        }
        builtins += s->command != 0;
    }
    if (p.background && builtins) {
        if (p.count == 1)
            kprintf("%s: only programs can run in the background\n", p.stages[0].argv[0]);
        else
            kprintf("built-in commands can't be part of a background line\n");
        return 2;
    }
    const struct fs_node *input = 0;
    if (p.input) {
        input = fs_lookup(shell_cwd, p.input);
        if (!input || input->is_dir) {
            kprintf("%s: %s\n", p.input, fs_error(input ? FS_IS_DIR : FS_NOT_FOUND));
            return 1;
        }
    }
    return run_parsed(&p, input);
}

/* ---- scripts ----------------------------------------------------------- */

enum { MAX_DEPTH = 4 };

void shell_cmd_exit(int argc, char **argv)
{
    if (!script_depth) {
        if (desktop_active()) {
            console_terminal()->closing = 1; /* closes this terminal */
            return;
        }
        kprintf("exit: only works in a script or a desktop terminal (shutdown powers off)\n");
        builtin_status = 1;
        return;
    }
    script_exit = 1;
    int code = 0, negative = argc > 1 && argv[1][0] == '-';
    for (const char *c = argc > 1 ? argv[1] + negative : ""; *c >= '0' && *c <= '9'; ++c)
        code = code * 10 + (*c - '0');
    builtin_status = argc > 1 ? (negative ? -code : code) : last_status;
}

/* sh file [args]: runs each line of a file as if typed. # starts a
   comment line; $1..$9 are the arguments; it stops at exit or Ctrl+C. */
void shell_cmd_sh(int argc, char **argv)
{
    if (argc < 2) {
        kprintf("usage: sh file [arguments...]\n");
        builtin_status = 2;
        return;
    }
    if (script_depth == MAX_DEPTH) {
        kprintf("sh: scripts nested more than %d deep\n", MAX_DEPTH);
        builtin_status = 2;
        return;
    }
    struct fs_node *file = fs_lookup(shell_cwd, argv[1]);
    if (!file || file->is_dir) {
        kprintf("sh: %s: %s\n", argv[1], fs_error(file ? FS_IS_DIR : FS_NOT_FOUND));
        builtin_status = 1;
        return;
    }
    /* A copy: the script may change its own file while it runs. */
    char *text = kmalloc(file->size + 1);
    if (!text) {
        kprintf("sh: not enough memory\n");
        builtin_status = 1;
        return;
    }
    memcpy(text, file->data, file->size);
    text[file->size] = 0;

    int saved_argc = script_argc;
    char **saved_argv = script_argv;
    script_argc = argc - 1;
    script_argv = argv + 1;
    ++script_depth;
    int status = 0;
    unsigned number = 0;
    for (char *at = text; *at && !script_exit;) {
        char *end = at;
        while (*end && *end != '\n')
            ++end;
        char *next = *end ? end + 1 : end;
        *end = 0;
        ++number;
        if (end > at && end[-1] == '\r')
            end[-1] = 0;
        while (*at == ' ' || *at == '\t')
            ++at;
        if (*at && *at != '#') {
            if (strlen(at) >= LINE_MAX) {
                kprintf("sh: %s line %u is too long\n", argv[1], number);
            } else {
                status = last_status = run_line(at);
                process_report();
                if (status == 130) {
                    kprintf("sh: %s stopped\n", argv[1]);
                    break;
                }
            }
        }
        at = next;
    }
    if (script_exit) {
        status = builtin_status;
        script_exit = 0;
    }
    --script_depth;
    script_argc = saved_argc;
    script_argv = saved_argv;
    kfree(text);
    builtin_status = status;
}

void shell_run(int first)
{
    struct terminal *term = console_terminal();
    struct shell_state *s = kzalloc(sizeof *s);
    if (!s) {
        kprintf("shell: out of memory\n");
        return;
    }
    term->shell = s;
    term->shell_task = task_current();
    s->cwd = fs_lookup(0, "/home");
    if (!s->cwd)
        s->cwd = fs_root();
    fs_keep(0, s->cwd);
    if (first)
        commands_print_banner();
    if (fs_lookup(0, "/etc/startup")) {
        char *startup[] = {"sh", "/etc/startup"};
        shell_cmd_sh(2, startup);
    }
    if (term->start_command) { /* a program asked for this terminal to run something */
        char *command = term->start_command;
        term->start_command = 0;
        kprintf("%s\n", command);
        history_add(command);
        last_status = run_line(command);
        kfree(command);
    }

    char line[LINE_MAX];
    while (!term->closing) {
        process_report();
        read_line(line);
        if (line[0] && !term->closing) {
            history_add(line);
            ai_learn_command(line);
            last_status = run_line(line);
        }
    }
    fs_keep(s->cwd, 0);
    term->shell = 0;
    kfree(s);
}
