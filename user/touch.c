/* touch file...: creates empty files if they don't exist yet. */
#include "sys.h"

int main(int argc, char **argv)
{
    struct entry entry;
    int status = 0;
    if (argc < 2) {
        eprint("usage: touch file...\n");
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        if (get_info(argv[i], &entry) >= 0)
            continue;
        int file = file_open(argv[i], WRITE_ONLY | CREATE);
        if (file < 0) {
            fail("touch", argv[i], file);
            status = 1;
        } else {
            file_close(file);
        }
    }
    return status;
}
