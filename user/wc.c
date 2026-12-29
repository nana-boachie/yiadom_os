/* wc [file...]: counts lines, words and bytes of files, or of what is
   piped in (primes -l 100 | wc). */
#include "sys.h"

static char buffer[512];
static int lines, words, bytes, in_word;

static void count(int length)
{
    for (int i = 0; i < length; i++) {
        char c = buffer[i];
        int space = c == ' ' || c == '\n' || c == '\t';
        lines += c == '\n';
        words += !space && !in_word;
        in_word = !space;
    }
    bytes += length;
}

static void show(const char *name)
{
    print_num_right(lines, 6);
    print(" lines ");
    print_num_right(words, 6);
    print(" words ");
    print_num_right(bytes, 6);
    print(" bytes");
    if (name) {
        print("  ");
        print(name);
    }
    print("\n");
    lines = words = bytes = in_word = 0;
}

int main(int argc, char **argv)
{
    int n, status = 0;
    if (argc < 2) {
        while ((n = read_input(buffer, sizeof buffer)) > 0)
            count(n);
        show(0);
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        int file = file_open(argv[i], READ_ONLY);
        if (file < 0) {
            fail("wc", argv[i], file);
            status = 1;
            continue;
        }
        while ((n = file_read(file, buffer, sizeof buffer)) > 0)
            count(n);
        file_close(file);
        if (n < 0) {
            fail("wc", argv[i], n);
            status = 1;
        }
        show(argv[i]);
    }
    return status;
}
