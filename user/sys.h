#ifndef YIADOM_SYS_H
#define YIADOM_SYS_H

#include <stddef.h>
#include <stdint.h>

/* The Yiadom OS runtime for C programs: system calls, text output, input,
   files, windows and the network. A program is one file, user/<name>.c,
   that includes this and defines main; build.ps1 links it with sys.c.

   Programs run in ring 3 at 0x40000000 with their own memory. They reach
   the kernel only through `int 0x80` (see syscall in sys.c). */

int main(int argc, char **argv);
void exit(int code) __attribute__((noreturn));
int syscall(uint32_t number, uint32_t a, uint32_t b, uint32_t c);

/* ---- text ---- */
size_t strlen(const char *text);
int strcmp(const char *a, const char *b);
char *strchr(const char *text, int c);
char *strstr(const char *text, const char *part);
void *memcpy(void *to, const void *from, size_t count);
void *memmove(void *to, const void *from, size_t count);
void *memset(void *to, int value, size_t count);
int memcmp(const void *a, const void *b, size_t count);
int starts_with(const char *text, const char *start);
int contains(const char *text, const char *part, int any_case);
int lower(int c); /* the lower-case form of a letter */
int is_digit(int c);
int parse_int(const char *text, int *value); /* 0 if it isn't a whole number */
char *num_text(int value, char space[12]);   /* returns space */
/* Adds text to a string in `size` bytes, cutting it off if it doesn't fit. */
void append(char *to, size_t size, const char *text);

/* ---- output ----
   Printed text is collected and sent in blocks, much faster than many small
   writes. It goes out when the buffer fills, before anything that waits for
   the user or prints an error, and at the end. */
void print(const char *text);
void print_bytes(const void *bytes, size_t length);
void print_num(int value);
void print_left(const char *text, size_t width); /* with spaces after it up to width */
void print_num_right(int value, size_t width);   /* ... in front of it */
void print_args(int argc, char **argv, int first); /* from `first` on, with spaces between */
void flush(void);
void eprint(const char *text); /* straight to the screen, even inside a pipe */
/* background * 16 + foreground, e.g. 0x0B for light cyan (only on the screen) */
void set_color(int color);

/* ---- input ---- */
/* Reads one line without its newline: typed, piped in or from < file. Its
   length, or -1 at the end of the input (Ctrl+D when typing). */
int read_line(char *line, size_t size);
/* Makes read_line and read_all_lines read a file instead; nothing changes
   for path 0. 0 (after saying why) if it can't be opened. */
int read_from(const char *program, const char *path);
/* The nth argument that isn't an option (-x), nor the value after `valued`;
   0 if there are fewer. */
const char *operand(int argc, char **argv, int nth, const char *valued);
int read_input(void *buffer, size_t size); /* raw bytes; 0 at the end */
/* Every line of input, in memory: how many, or -1 if it doesn't fit. */
int read_all_lines(char ***lines);
int has_flag(int argc, char **argv, const char *flag);
/* The number after `flag`: 1 and *value set, 0 if not given, -1 if wrong. */
int option_num(int argc, char **argv, const char *flag, int *value);

/* ---- the system ---- */
void sleep_ms(uint32_t milliseconds);
uint32_t time_ms(void); /* since the system started */
uint32_t my_pid(void);
void *alloc(size_t bytes); /* zeroed memory, kept until the program ends; 0 if full */
int spawn(const char *command, int detached); /* its pid, or below 0 */
int wait_for(int pid); /* its exit code; below 0 if it crashed */
int open_terminal(const char *command); /* a new terminal running it; 0 if it can't */

struct date {
    uint32_t year, month, day, hour, minute, second, weekday; /* 0 = Sunday */
};
void get_date(struct date *now);

struct mouse {
    int32_t x, y; /* 0-639, 0-399 on the text screen */
    uint32_t buttons; /* 1 left, 2 right, 4 middle */
    uint32_t events;  /* changes with every movement */
};
int mouse_now(struct mouse *m);  /* 0 without a mouse */
int mouse_wait(struct mouse *m); /* until it differs from *m */

/* The clipboard, shared with the terminals and other programs. */
void clipboard_set(const void *text, size_t length);
int clipboard_get(void *buffer, size_t size); /* how many bytes it copied */

/* ---- files ----
   Calls return 0 or more when they work, and minus an error code if not. */
enum { READ_ONLY = 1, WRITE_ONLY = 2, CREATE = 4, TRUNCATE = 8, APPEND = 16 };
enum { NOT_FOUND = -1, EXISTS = -2, NOT_FOLDER = -3, IS_FOLDER = -4, NOT_EMPTY = -5, BAD_NAME = -6 };
enum { PATH_SIZE = 256 };

struct entry {
    uint32_t size, is_folder;
    char name[32];
};

int file_open(const char *path, int flags); /* a handle; also opens folders */
int file_read(int file, void *buffer, size_t size); /* 0 at the end */
int file_write(int file, const void *data, size_t size);
void file_close(int file);
int folder_next(int folder, struct entry *entry); /* 0 after the last one */
int get_info(const char *path, struct entry *entry);
int is_folder(const char *path);
int make_folder(const char *path);
int remove_path(const char *path, int recursive);
int rename_path(const char *from, const char *to); /* into `to` if it is a folder */
int change_folder(const char *path); /* this program's folder only */
void current_folder(char path[PATH_SIZE]);
void join_path(char out[PATH_SIZE], const char *folder, const char *name);
const char *base_name(const char *path); /* "a/b/c.txt" gives "c.txt" */
const char *error_text(int code);
void fail(const char *program, const char *what, int code); /* "program: what: why" */

/* ---- full-screen programs in a terminal ---- */
void screen_size(int *columns, int *rows);
void screen_put(int row, int column, const uint16_t *cells, int count); /* character | color << 8 */
void screen_cursor(int row, int column);
void screen_clear(void);
void raw_keys(int on); /* Ctrl+C arrives as key 3 instead of stopping the program */
int get_key(void);     /* waits for one; arrows and the like are 0x80 and up */

enum {
    KEY_UP = 0x80, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END,
    KEY_DELETE, KEY_PAGE_UP, KEY_PAGE_DOWN,
};

/* ---- windows ----
   A tile on the desktop to draw in with 0xRRGGBB colours. Drawing is sent
   in batches, by window_flush and when waiting for an event. */
enum { EVENT_REDRAW = 1, EVENT_KEY, EVENT_MOUSE_DOWN, EVENT_MOUSE_UP, EVENT_MOUSE_MOVE, EVENT_CLOSE,
       EVENT_PASTE /* Alt+V: put the clipboard in */ };
#define FOREVER 0xFFFFFFFFu

struct event {
    uint16_t kind, key;
    int16_t x, y; /* EVENT_REDRAW: the window's width and height */
    uint32_t buttons;
};

int window_open(void); /* 0 without a desktop, or with all 8 tiles in use */
void window_close(void);
int window_event(struct event *event, uint32_t timeout_ms); /* 0 if none came */
void window_flush(void);
void draw_fill(int x, int y, int width, int height, uint32_t color);
void draw_line(int x0, int y0, int x1, int y1, uint32_t color);
void draw_text(int x, int y, const char *text, uint32_t color, uint32_t background); /* 8 x 16 letters */
void draw_bytes(int x, int y, const char *text, int length, uint32_t color, uint32_t background);

/* ---- the network ---- addresses are numbers: 10.0.2.15 is 0x0A00020F */
struct net_info {
    uint32_t ip, mask, gateway, dns;
    uint8_t mac[6], card, configured;
};
void net_info(struct net_info *info);
int resolve(const char *name, uint32_t *ip); /* 0, -1 no such name, -2 no answer */
int ping(uint32_t ip, uint32_t sequence, uint32_t timeout_ms); /* ms, or -1 */
char *ip_text(uint32_t ip, char space[16]);
int tcp_receive(int connection, void *buffer, size_t size); /* 0 once they closed, -1 if it broke */
void tcp_close(int connection);
/* Asks a web server for http://host[:port]/path. A connection to read the
   answer from, or 0 and why in *error. */
int http_get(const char *url, const char *agent, const char **error);

/* ---- the tiny AI ---- */
struct ai_stats {
    uint32_t text_chars, commands, used, slots;
};
void ai_learn(const void *text, size_t length);
int ai_say(char *buffer, size_t size); /* continues the text in it; the whole length */
void ai_stats(struct ai_stats *stats);
void ai_forget(void);

#endif
