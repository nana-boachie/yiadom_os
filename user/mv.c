/* mv from to: moves or renames a file or folder (into `to` if it is a folder). */
#include "sys.h"

int main(int argc, char **argv)
{
    if (argc != 3) {
        eprint("usage: mv from to\n");
        return 2;
    }
    int code = rename_path(argv[1], argv[2]);
    if (code < 0)
        fail("mv", argv[1], code);
    return code < 0;
}
