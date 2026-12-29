/* cp from to: copies a file (into `to` if it is a folder). */
#include "sys.h"

/* Returns 0 or an error code; *about says which path it is about. */
static int copy(const char *from, const char *to, const char **about)
{
    static char target[PATH_SIZE], buffer[2048];
    struct entry entry;
    *about = from;
    int n = get_info(from, &entry);
    if (n < 0)
        return n;
    if (entry.is_folder)
        return IS_FOLDER;
    *about = to;
    if (is_folder(to)) {
        join_path(target, to, base_name(from));
        to = target;
    }
    if (get_info(to, &entry) >= 0)
        return EXISTS;
    int out = file_open(to, WRITE_ONLY | CREATE | TRUNCATE);
    if (out < 0)
        return out;
    *about = from;
    int in = file_open(from, READ_ONLY);
    if (in < 0)
        return in;
    while ((n = file_read(in, buffer, sizeof buffer)) > 0) {
        int written = file_write(out, buffer, (size_t)n);
        if (written < 0) {
            *about = to;
            return written;
        }
    }
    return n;
}

int main(int argc, char **argv)
{
    const char *about;
    if (argc != 3) {
        eprint("usage: cp from to\n");
        return 2;
    }
    int code = copy(argv[1], argv[2], &about);
    if (code < 0)
        fail("cp", about, code);
    return code < 0;
}
