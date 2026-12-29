/* write file text...: replaces a file's contents with one line of text. */
#include "sys.h"

int main(int argc, char **argv)
{
    if (argc < 2) {
        eprint("usage: write file text...\n");
        return 2;
    }
    int file = file_open(argv[1], WRITE_ONLY | CREATE | TRUNCATE), code = file;
    for (int i = 2; i < argc && code >= 0; i++) {
        if (i > 2)
            code = file_write(file, " ", 1);
        if (code >= 0)
            code = file_write(file, argv[i], strlen(argv[i]));
    }
    if (code >= 0)
        code = file_write(file, "\n", 1);
    if (code < 0)
        fail("write", argv[1], code);
    return code < 0;
}
