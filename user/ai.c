/* ai: the tiny AI built into Yiadom.
     ai                      what it has learned
     ai learn [file|url...]  learn from files, web pages (http://) or piped text
     ai say [start...]       write text in the style it learned
     ai forget               start again from nothing
   It also learns every command you type and suggests the rest in grey. */
#include "sys.h"

/* Strips HTML down to its text as it streams past. */
static struct {
    int in_tag, name_done, in_entity;
    int skipping; /* inside <script> or <style> */
    char tag[9];
    int tag_length;
} html;

static char *end_tag(char *to)
{
    static const char *const breaks[] = { "p", "br", "li", "tr", "div" };
    const char *tag = html.tag;
    html.in_tag = 0;
    html.tag[html.tag_length] = '\0';
    if (!strcmp(tag, "script") || !strcmp(tag, "style")) {
        html.skipping = 1;
    } else if (!strcmp(tag, "/script") || !strcmp(tag, "/style")) {
        html.skipping = 0;
    } else if (!html.skipping) {
        int new_line = tag[0] == 'h' && html.tag_length == 2; /* headings */
        for (unsigned i = 0; i < sizeof breaks / sizeof breaks[0]; i++)
            new_line |= !strcmp(tag, breaks[i]);
        if (new_line)
            *to++ = '\n';
    }
    return to;
}

/* The text among `length` bytes of a page; never longer than they are. */
static size_t strip_html(const char *data, size_t length, char *text)
{
    char *to = text;
    for (size_t i = 0; i < length; i++) {
        char c = data[i];
        int letter = lower(c) >= 'a' && lower(c) <= 'z';
        if (html.in_tag) {
            if (c == '>') {
                to = end_tag(to);
            } else if (!html.tag_length && !html.name_done && !letter && c != '/' && c != '!') {
                html.in_tag = 0; /* "1 < 2" is not a tag */
            } else if (c == ' ' || c == '\t' || c == '\n' || c == '\r' || html.tag_length == 8) {
                html.name_done = 1;
            } else if (!html.name_done) {
                html.tag[html.tag_length++] = (char)lower(c);
            }
        } else if (c == '<') {
            html.in_tag = 1;
            html.name_done = html.tag_length = 0;
        } else if (html.skipping) {
            continue;
        } else if (html.in_entity) {
            html.in_entity = c != ';' && c != ' ';
        } else if (c == '&') {
            html.in_entity = 1;
            *to++ = ' ';
        } else if ((c >= 32 && c < 127) || c == '\n') {
            *to++ = c;
        }
    }
    return (size_t)(to - text);
}

static char buffer[2048], text[2048];

static void learned(const char *what, size_t count)
{
    print("ai: learned ");
    print_num((int)count);
    print(" characters from ");
    print(what);
    print("\n");
}

static const char *learn_page(int connection, size_t *count)
{
    int n, first = 1, matched = 0; /* how much of "\r\n\r\n", which ends the headers */
    while ((n = tcp_receive(connection, buffer, sizeof buffer)) > 0) {
        int i = 0;
        if (first) {
            if (n >= 12 && buffer[9] == '3')
                return "the page has moved (give its new address)";
            if (n < 12 || buffer[9] != '2')
                return "the server didn't send the page";
            first = 0;
        }
        for (; i < n && matched < 4; i++) {
            if (buffer[i] == (matched % 2 ? '\n' : '\r'))
                matched++;
            else
                matched = buffer[i] == '\r';
        }
        size_t made = strip_html(buffer + i, (size_t)(n - i), text);
        ai_learn(text, made);
        *count += made;
    }
    return n < 0 ? "the connection broke part way" : 0;
}

static int learn_url(const char *url)
{
    const char *error = 0;
    size_t count = 0;
    int connection = http_get(url, "yiadom-ai", &error);
    if (connection) {
        memset(&html, 0, sizeof html);
        error = learn_page(connection, &count);
        tcp_close(connection);
    }
    if (!error) {
        learned(url, count);
        return 0;
    }
    eprint("ai: ");
    eprint(url);
    eprint(": ");
    eprint(error);
    eprint("\n");
    return 1;
}

static int learn_file(const char *path)
{
    int n, file = file_open(path, READ_ONLY);
    if (file < 0) {
        fail("ai", path, file);
        return 1;
    }
    size_t count = 0;
    while ((n = file_read(file, buffer, sizeof buffer)) > 0) {
        ai_learn(buffer, (size_t)n);
        count += (size_t)n;
    }
    file_close(file);
    if (n < 0) {
        fail("ai", path, n);
        return 1;
    }
    learned(path, count);
    return 0;
}

static void show_stats(void)
{
    struct ai_stats s;
    ai_stats(&s);
    print("Tiny AI: a character model that learns as you use Yiadom.\n  commands learned   ");
    print_num((int)s.commands);
    print("\n  text learned       ");
    print_num((int)s.text_chars);
    print(" characters\n  memory used        ");
    print_num(s.slots ? (int)(s.used * 100 / s.slots) : 0);
    print("% of its 64 KiB\n\n"
          "Type a command and it guesses the rest in grey: Right arrow takes it.\n"
          "  ai learn file...      learn from files (or: cat notes.txt | ai learn)\n"
          "  ai learn http://...   learn from a web page, when online\n"
          "  ai say [start]        write text in the style it learned\n"
          "  ai forget             start again from nothing\n");
}

int main(int argc, char **argv)
{
    const char *command = argc > 1 ? argv[1] : "";
    int status = 0, n;
    if (!command[0]) {
        show_stats();
    } else if (!strcmp(command, "learn") && argc == 2) {
        size_t count = 0;
        while ((n = read_input(buffer, sizeof buffer)) > 0) {
            ai_learn(buffer, (size_t)n);
            count += (size_t)n;
        }
        learned("the input", count);
    } else if (!strcmp(command, "learn")) {
        for (int i = 2; i < argc; i++) {
            int url = starts_with(argv[i], "http://") || starts_with(argv[i], "https://");
            status |= url ? learn_url(argv[i]) : learn_file(argv[i]);
        }
    } else if (!strcmp(command, "say")) {
        struct ai_stats s;
        ai_stats(&s);
        if (s.text_chars < 200) {
            eprint("ai: it hasn't read enough yet; teach it with 'ai learn file' or 'ai learn http://...'\n");
            return 1;
        }
        for (int i = 2; i < argc; i++) {
            append(buffer, 200, argv[i]);
            append(buffer, 200, " ");
        }
        n = ai_say(buffer, 1024);
        print_bytes(buffer, (size_t)n);
        print("\n");
    } else if (!strcmp(command, "forget")) {
        ai_forget();
        print("ai: forgot everything it learned\n");
    } else {
        eprint("usage: ai [learn [file|http://...]... | say [start] | forget]\n");
        status = 2;
    }
    return status;
}
