/* rm [-r] path...: deletes files, or folders and their contents with -r. */
#include "sys.h"

int main(int argc, char **argv)
{
    int recursive = argc > 1 && !strcmp(argv[1], "-r"), status = 0;
    if (argc < 2 + recursive) {
        eprint("usage: rm [-r] path...\n");
        return 2;
    }
    for (int i = 1 + recursive; i < argc; i++) {
        int code = remove_path(argv[i], recursive);
        if (code >= 0)
            continue;
        status = 1;
        if (code == NOT_EMPTY) {
            eprint("rm: ");
            eprint(argv[i]);
            eprint(": folder is not empty (use rm -r)\n");
        } else {
            fail("rm", argv[i], code);
        }
    }
    return status;
}
