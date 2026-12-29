/* fetch http://host[:port]/path [file]: downloads a web page over HTTP. */
#include "sys.h"

static char head[4097], url[PATH_SIZE];

static int problem(const char *message)
{
    eprint("fetch: ");
    eprint(message);
    eprint("\n");
    return 1;
}

/* Copies the Location header's value into `url`; 0 if there is none. */
static int find_location(const char *line)
{
    while ((line = strchr(line, '\n'))) {
        const char *name = "location:";
        for (line++; *name && lower(*line) == *name; name++)
            line++;
        if (*name)
            continue;
        size_t n = 0;
        while (*line == ' ')
            line++;
        while (line[n] > ' ' && n + 1 < sizeof url) {
            url[n] = line[n];
            n++;
        }
        url[n] = '\0';
        return n != 0;
    }
    return 0;
}

enum { DONE, FAILED, MOVED };

static int receive(int connection, int file)
{
    size_t have = 0;
    char *body = 0;
    int n, total = 0;
    /* The headers come first, ending in an empty line. */
    while (!body) {
        if (have == sizeof head - 1)
            return problem("the answer's headers are too long");
        n = tcp_receive(connection, head + have, sizeof head - 1 - have);
        if (n <= 0)
            return problem("no proper answer from the server");
        have += (size_t)n;
        head[have] = '\0';
        body = strstr(head, "\r\n\r\n");
    }
    body[2] = '\0'; /* the headers end here now */
    body += 4;
    char kind = strlen(head) > 12 ? head[9] : 0; /* "HTTP/1.0 200 OK" */
    if (kind == '3' && find_location(head))
        return MOVED;
    if (kind != '2') {
        *strchr(head, '\r') = '\0';
        eprint("fetch: the server says ");
        eprint(strlen(head) > 9 ? head + 9 : "nothing useful");
        eprint("\n");
        return FAILED;
    }
    n = (int)(head + have - body);
    do {
        if (file < 0)
            print_bytes(body, (size_t)n);
        else if (n && file_write(file, body, (size_t)n) < 0)
            return problem("couldn't write the file");
        total += n;
        body = head;
    } while ((n = tcp_receive(connection, head, sizeof head - 1)) > 0);
    if (n < 0)
        return problem("the connection broke part way");
    if (file >= 0) {
        char number[12];
        eprint("fetch: saved ");
        eprint(num_text(total, number));
        eprint(" bytes\n");
    }
    return DONE;
}

int main(int argc, char **argv)
{
    int file = -1;
    if (argc < 2) {
        eprint("usage: fetch http://host[:port]/path [file]   (e.g. fetch http://example.com/)\n");
        return 2;
    }
    if (argc > 2) {
        file = file_open(argv[2], WRITE_ONLY | CREATE | TRUNCATE);
        if (file < 0) {
            fail("fetch", argv[2], file);
            return 1;
        }
    }
    append(url, sizeof url, argv[1]);
    for (int i = 0; i < 4; i++) {
        const char *error;
        int connection = http_get(url, "yiadom-fetch", &error);
        if (!connection)
            return problem(error);
        int result = receive(connection, file);
        tcp_close(connection);
        if (result != MOVED)
            return result;
        eprint("fetch: moved to ");
        eprint(url);
        eprint("\n");
    }
    return problem("too many redirects");
}
