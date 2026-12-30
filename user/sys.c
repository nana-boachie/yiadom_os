/* The runtime every program is linked with. Each function goes into a
   section of its own, so a program only carries the ones it uses. */
#include "sys.h"

enum {
    EXIT, WRITE, READ_LINE, GET_KEY, SLEEP, TIME, GETPID, SBRK, READ_FILE, WRITE_FILE,
    APPEND_FILE, SPAWN, WAIT, OPEN, CLOSE, READ, WRITE_TO, SEEK, STAT, READ_DIR,
    MAKE_DIR, REMOVE, RENAME, COLOR, DATE, CHANGE_DIR, CURRENT_DIR, MOUSE, WINDOW_OPEN, WINDOW_DRAW,
    WINDOW_EVENT, WINDOW_CLOSE, NET_INFO, RESOLVE, PING, TCP_CONNECT, TCP_SEND, TCP_RECEIVE, TCP_CLOSE, AI_LEARN,
    AI_SAY, AI_STATS, AI_FORGET, SCREEN, TERMINAL, CLIPBOARD,
};

enum { INPUT = 0, ERRORS = 2 }; /* handles that are always open */

#define PTR(p) ((uint32_t)(uintptr_t)(p))

/* eax holds the call number, ebx, ecx and edx the arguments, and the result
   comes back in eax. */
int syscall(uint32_t number, uint32_t a, uint32_t b, uint32_t c)
{
    int result;
    __asm__ volatile("int $0x80" : "=a"(result) : "a"(number), "b"(a), "c"(b), "d"(c) : "memory");
    return result;
}

void exit(int code)
{
    flush();
    syscall(EXIT, (uint32_t)code, 0, 0);
    for (;;)
        ;
}

/* The kernel starts a program here, with argc and argv on the stack as if
   it had been called from C. */
void _start(int argc, char **argv);
void _start(int argc, char **argv)
{
    exit(main(argc, argv));
}

/* ---- text ----------------------------------------------------------------- */

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

char *strchr(const char *text, int c)
{
    for (; *text != (char)c; text++) {
        if (!*text)
            return 0;
    }
    return (char *)text;
}

char *strstr(const char *text, const char *part)
{
    for (;; text++) {
        if (starts_with(text, part))
            return (char *)text;
        if (!*text)
            return 0;
    }
}

int starts_with(const char *text, const char *start)
{
    while (*start) {
        if (*text++ != *start++)
            return 0;
    }
    return 1;
}

int contains(const char *text, const char *part, int any_case)
{
    for (;; text++) {
        size_t i = 0;
        while (part[i] && (any_case ? lower(text[i]) == lower(part[i]) : text[i] == part[i]))
            i++;
        if (!part[i])
            return 1;
        if (!*text)
            return 0;
    }
}

int lower(int c)
{
    return c >= 'A' && c <= 'Z' ? c + 32 : c;
}

int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

int parse_int(const char *text, int *value)
{
    while (*text == ' ' || *text == '\t')
        text++;
    int negative = *text == '-', digits = 0, n = 0;
    for (text += negative; is_digit(*text); text++) {
        if (++digits > 9)
            return 0;
        n = n * 10 + (*text - '0');
    }
    while (*text == ' ' || *text == '\t')
        text++;
    if (!digits || *text)
        return 0;
    *value = negative ? -n : n;
    return 1;
}

char *num_text(int value, char space[12])
{
    char digits[12];
    uint32_t n = value < 0 ? 0u - (uint32_t)value : (uint32_t)value;
    int count = 0, at = 0;
    do {
        digits[count++] = (char)('0' + n % 10);
    } while (n /= 10);
    if (value < 0)
        space[at++] = '-';
    while (count)
        space[at++] = digits[--count];
    space[at] = '\0';
    return space;
}

void append(char *to, size_t size, const char *text)
{
    size_t at = strlen(to);
    while (*text && at + 1 < size)
        to[at++] = *text++;
    to[at] = '\0';
}

/* ---- output --------------------------------------------------------------- */

static char out[512];
static size_t out_length;

void flush(void)
{
    if (out_length)
        syscall(WRITE, PTR(out), out_length, 0);
    out_length = 0;
}

void print_bytes(const void *bytes, size_t length)
{
    if (out_length + length > sizeof out)
        flush();
    if (length > sizeof out) {
        syscall(WRITE, PTR(bytes), length, 0);
        return;
    }
    memcpy(out + out_length, bytes, length);
    out_length += length;
}

void print(const char *text)
{
    print_bytes(text, strlen(text));
}

void print_num(int value)
{
    char space[12];
    print(num_text(value, space));
}

void print_left(const char *text, size_t width)
{
    print(text);
    for (size_t i = strlen(text); i < width; i++)
        print(" ");
}

void print_num_right(int value, size_t width)
{
    char space[12];
    num_text(value, space);
    for (size_t i = strlen(space); i < width; i++)
        print(" ");
    print(space);
}

void print_args(int argc, char **argv, int first)
{
    for (int i = first; i < argc; i++) {
        if (i > first)
            print(" ");
        print(argv[i]);
    }
}

void eprint(const char *text)
{
    flush();
    syscall(WRITE_TO, ERRORS, PTR(text), strlen(text));
}

void set_color(int color)
{
    flush();
    syscall(COLOR, (uint32_t)color, 0, 0);
}

/* ---- input ---------------------------------------------------------------- */

static int input; /* the open file read_line reads, or 0 */

int read_line(char *line, size_t size)
{
    flush();
    int n = syscall(READ_LINE, PTR(line), size - 1, (uint32_t)input);
    line[n > 0 ? n : 0] = '\0';
    return n < 0 ? -1 : n;
}

int read_from(const char *program, const char *path)
{
    int file = path ? file_open(path, READ_ONLY) : 0;
    if (file >= 0 && path && is_folder(path))
        file = IS_FOLDER;
    if (file < 0) {
        fail(program, path, file);
        return 0;
    }
    input = file;
    return 1;
}

const char *operand(int argc, char **argv, int nth, const char *valued)
{
    for (int i = 1; i < argc; i++) {
        if (valued && !strcmp(argv[i], valued))
            i++;
        else if ((argv[i][0] != '-' || !argv[i][1]) && !nth--)
            return argv[i];
    }
    return 0;
}

int read_input(void *buffer, size_t size)
{
    flush();
    int n = syscall(READ, INPUT, PTR(buffer), size);
    return n < 0 ? 0 : n;
}

int read_all_lines(char ***lines)
{
    static char line[512];
    char *text = 0;
    int count = 0, n;
    /* Each line goes right after the last: alloc hands out memory in order. */
    while ((n = read_line(line, sizeof line)) >= 0) {
        char *copy = alloc((size_t)n + 1);
        if (!copy)
            return -1;
        if (!text)
            text = copy;
        memcpy(copy, line, (size_t)n + 1);
        count++;
    }
    char *raw = alloc((size_t)count * sizeof(char *) + 4);
    if (!raw)
        return -1;
    char **list = (char **)(((uintptr_t)raw + 3) & ~(uintptr_t)3); /* a list of pointers must be aligned */
    for (int i = 0; i < count; i++) {
        list[i] = text;
        text += strlen(text) + 1;
    }
    *lines = list;
    return count;
}

int has_flag(int argc, char **argv, const char *flag)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], flag))
            return 1;
    }
    return 0;
}

int option_num(int argc, char **argv, const char *flag, int *value)
{
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], flag))
            return i + 1 < argc && parse_int(argv[i + 1], value) ? 1 : -1;
    }
    return 0;
}

/* ---- the system ----------------------------------------------------------- */

void sleep_ms(uint32_t milliseconds)
{
    flush();
    syscall(SLEEP, milliseconds, 0, 0);
}

uint32_t time_ms(void)
{
    return (uint32_t)syscall(TIME, 0, 0, 0);
}

uint32_t my_pid(void)
{
    return (uint32_t)syscall(GETPID, 0, 0, 0);
}

void *alloc(size_t bytes)
{
    int start = syscall(SBRK, bytes, 0, 0);
    return start == -1 ? 0 : (void *)(uintptr_t)(uint32_t)start;
}

int spawn(const char *command, int detached)
{
    flush();
    return syscall(SPAWN, PTR(command), strlen(command), (uint32_t)detached);
}

int wait_for(int pid)
{
    flush();
    return syscall(WAIT, (uint32_t)pid, 0, 0);
}

int open_terminal(const char *command)
{
    return syscall(TERMINAL, PTR(command), strlen(command), 0) == 0;
}

void get_date(struct date *now)
{
    syscall(DATE, PTR(now), 0, 0);
}

int mouse_now(struct mouse *m)
{
    return syscall(MOUSE, 0, 0, PTR(m)) == 0;
}

int mouse_wait(struct mouse *m)
{
    flush();
    return syscall(MOUSE, m->events, 1, PTR(m)) == 0;
}

/* ---- files ---------------------------------------------------------------- */

int file_open(const char *path, int flags)
{
    return syscall(OPEN, PTR(path), (uint32_t)flags, 0);
}

int file_read(int file, void *buffer, size_t size)
{
    return syscall(READ, (uint32_t)file, PTR(buffer), size);
}

int file_write(int file, const void *data, size_t size)
{
    return syscall(WRITE_TO, (uint32_t)file, PTR(data), size);
}

void file_close(int file)
{
    syscall(CLOSE, (uint32_t)file, 0, 0);
}

int folder_next(int folder, struct entry *entry)
{
    return syscall(READ_DIR, (uint32_t)folder, PTR(entry), 0) > 0;
}

int get_info(const char *path, struct entry *entry)
{
    return syscall(STAT, PTR(path), PTR(entry), 0);
}

int is_folder(const char *path)
{
    struct entry entry;
    return get_info(path, &entry) >= 0 && entry.is_folder;
}

int make_folder(const char *path)
{
    return syscall(MAKE_DIR, PTR(path), 0, 0);
}

int remove_path(const char *path, int recursive)
{
    return syscall(REMOVE, PTR(path), (uint32_t)recursive, 0);
}

int rename_path(const char *from, const char *to)
{
    return syscall(RENAME, PTR(from), PTR(to), 0);
}

int change_folder(const char *path)
{
    return syscall(CHANGE_DIR, PTR(path), 0, 0);
}

void current_folder(char path[PATH_SIZE])
{
    path[0] = '\0';
    syscall(CURRENT_DIR, PTR(path), PATH_SIZE, 0);
    path[PATH_SIZE - 1] = '\0';
}

void join_path(char out_path[PATH_SIZE], const char *folder, const char *name)
{
    size_t length = strlen(folder);
    out_path[0] = '\0';
    if (length && name[0] != '/') {
        append(out_path, PATH_SIZE, folder);
        if (folder[length - 1] != '/')
            append(out_path, PATH_SIZE, "/");
    }
    append(out_path, PATH_SIZE, name);
}

const char *base_name(const char *path)
{
    const char *name = path;
    for (; *path; path++) {
        if (path[0] == '/' && path[1] && path[1] != '/')
            name = path + 1;
    }
    return name;
}

/* The same wording the kernel uses. */
const char *error_text(int code)
{
    static const char *const messages[] = {
        "ok", "no such file or folder", "already exists", "not a folder", "is a folder",
        "folder is not empty", "invalid name", "out of memory", "in use as the current folder",
        "cannot move a folder into itself", "open in a program", "too many open files",
    };
    unsigned i = (unsigned)(code < 0 ? -code : code);
    return i < sizeof messages / sizeof messages[0] ? messages[i] : "failed";
}

void fail(const char *program, const char *what, int code)
{
    eprint(program);
    eprint(": ");
    eprint(what);
    eprint(": ");
    eprint(error_text(code));
    eprint("\n");
}

/* ---- full-screen programs in a terminal ------------------------------------ */

void screen_size(int *columns, int *rows)
{
    uint32_t n = (uint32_t)syscall(SCREEN, 0, 0, 0);
    *columns = (int)(n >> 16);
    *rows = (int)(n & 0xFFFF);
}

void screen_put(int row, int column, const uint16_t *cells, int count)
{
    syscall(SCREEN, 1 | (uint32_t)count << 8, (uint32_t)row << 16 | (uint32_t)column, PTR(cells));
}

void screen_cursor(int row, int column)
{
    syscall(SCREEN, 2, (uint32_t)row, (uint32_t)column);
}

void screen_clear(void)
{
    syscall(SCREEN, 3, 0, 0);
}

void raw_keys(int on)
{
    syscall(SCREEN, 4, (uint32_t)on, 0);
}

int get_key(void)
{
    flush();
    return syscall(GET_KEY, 0, 0, 0) & 0xFF;
}

/* ---- windows --------------------------------------------------------------- */

struct draw {
    uint32_t op;
    int32_t x, y, w, h;
    uint32_t color, background, text, length;
};

enum { BATCH = 64 };
static struct draw queue[BATCH];
static uint32_t queued;

int window_open(void)
{
    return syscall(WINDOW_OPEN, 0, 0, 0) >= 0;
}

void window_close(void)
{
    window_flush();
    syscall(WINDOW_CLOSE, 0, 0, 0);
}

void window_flush(void)
{
    if (queued)
        syscall(WINDOW_DRAW, PTR(queue), queued, 0);
    queued = 0;
}

static struct draw *add(uint32_t op, int x, int y, int w, int h, uint32_t color)
{
    if (queued == BATCH)
        window_flush();
    struct draw *d = &queue[queued++];
    d->op = op;
    d->x = x;
    d->y = y;
    d->w = w;
    d->h = h;
    d->color = color;
    return d;
}

void draw_fill(int x, int y, int width, int height, uint32_t color)
{
    add(1, x, y, width, height, color);
}

void draw_line(int x0, int y0, int x1, int y1, uint32_t color)
{
    add(2, x0, y0, x1, y1, color);
}

void draw_bytes(int x, int y, const char *text, int length, uint32_t color, uint32_t background)
{
    if (length <= 0)
        return;
    struct draw *d = add(3, x, y, 0, 0, color);
    d->background = background;
    d->text = PTR(text);
    d->length = (uint32_t)length;
    window_flush(); /* the text may not live until a later flush */
}

void draw_text(int x, int y, const char *text, uint32_t color, uint32_t background)
{
    draw_bytes(x, y, text, (int)strlen(text), color, background);
}

int window_event(struct event *event, uint32_t timeout_ms)
{
    window_flush();
    return syscall(WINDOW_EVENT, timeout_ms, 0, PTR(event)) == 1;
}

/* ---- the clipboard ----------------------------------------------------------- */

void clipboard_set(const void *text, size_t length)
{
    syscall(CLIPBOARD, PTR(text), length, 0);
}

int clipboard_get(void *buffer, size_t size)
{
    int n = syscall(CLIPBOARD, PTR(buffer), size, 1);
    return n < 0 ? 0 : n;
}

/* ---- the network ------------------------------------------------------------ */

void net_info(struct net_info *info)
{
    syscall(NET_INFO, 0, 0, PTR(info));
}

int resolve(const char *name, uint32_t *ip)
{
    return syscall(RESOLVE, PTR(name), strlen(name), PTR(ip));
}

int ping(uint32_t ip, uint32_t sequence, uint32_t timeout_ms)
{
    flush();
    return syscall(PING, ip, sequence, timeout_ms);
}

char *ip_text(uint32_t ip, char space[16])
{
    char number[12];
    space[0] = '\0';
    for (int shift = 24; shift >= 0; shift -= 8) {
        append(space, 16, num_text((int)(ip >> shift & 255), number));
        if (shift)
            append(space, 16, ".");
    }
    return space;
}

int tcp_receive(int connection, void *buffer, size_t size)
{
    return syscall(TCP_RECEIVE, (uint32_t)connection, PTR(buffer), size);
}

void tcp_close(int connection)
{
    syscall(TCP_CLOSE, (uint32_t)connection, 0, 0);
}

int http_get(const char *url, const char *agent, const char **error)
{
    char host[128], request[640];
    int port = 80;
    uint32_t ip;
    if (starts_with(url, "https://")) {
        *error = "https needs encryption (TLS), which Yiadom doesn't have yet; try http://";
        return 0;
    }
    if (starts_with(url, "http://"))
        url += 7;
    size_t n = 0;
    while (url[n] && url[n] != '/' && n + 1 < sizeof host) {
        host[n] = url[n];
        n++;
    }
    host[n] = '\0';
    const char *path = url[n] ? url + n : "/";
    char *colon = strchr(host, ':');
    if (colon) {
        *colon = '\0';
        if (!parse_int(colon + 1, &port))
            port = 0;
    }
    if (!host[0] || port < 1 || port > 65535 || path[0] != '/') {
        *error = "that doesn't look like a web address";
        return 0;
    }
    int result = resolve(host, &ip);
    if (result) {
        *error = result == -1 ? "no such host" : "no answer from DNS (is the network up? try 'net')";
        return 0;
    }
    int connection = syscall(TCP_CONNECT, ip, (uint32_t)port, 0);
    if (connection <= 0) {
        *error = connection == -1 ? "the server refused the connection"
               : connection == -2 ? "the server didn't answer" : "no network";
        return 0;
    }
    const char *const parts[] = {
        "GET ", path, " HTTP/1.0\r\nHost: ", host, "\r\nUser-Agent: ", agent, "\r\nConnection: close\r\n\r\n",
    };
    request[0] = '\0';
    for (unsigned i = 0; i < sizeof parts / sizeof parts[0]; i++)
        append(request, sizeof request, parts[i]);
    n = strlen(request);
    if (syscall(TCP_SEND, (uint32_t)connection, PTR(request), n) != (int)n) {
        *error = "the connection broke";
        tcp_close(connection);
        return 0;
    }
    return connection;
}

/* ---- the tiny AI ------------------------------------------------------------- */

void ai_learn(const void *text, size_t length)
{
    syscall(AI_LEARN, PTR(text), length, 0);
}

int ai_say(char *buffer, size_t size)
{
    int n = syscall(AI_SAY, PTR(buffer), size, 0);
    return n < 0 ? 0 : n;
}

void ai_stats(struct ai_stats *stats)
{
    syscall(AI_STATS, 0, 0, PTR(stats));
}

void ai_forget(void)
{
    syscall(AI_FORGET, 0, 0, 0);
}
