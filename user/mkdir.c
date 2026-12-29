/* mkdir [-p] path...: creates folders; -p also creates missing parents
   and doesn't mind folders that already exist. */
#include "sys.h"

static int make_parents(const char *path)
{
    char partial[PATH_SIZE];
    struct entry entry;
    if (strlen(path) >= PATH_SIZE)
        return BAD_NAME;
    for (size_t i = 0;; i++) {
        if (i && (path[i] == '/' || !path[i])) {
            partial[i] = '\0';
            int code = get_info(partial, &entry) < 0 ? make_folder(partial) : entry.is_folder ? 0 : NOT_FOLDER;
            if (code < 0)
                return code;
        }
        if (!path[i])
            return 0;
        partial[i] = path[i];
    }
}

int main(int argc, char **argv)
{
    int parents = argc > 1 && !strcmp(argv[1], "-p"), status = 0;
    if (argc < 2 + parents) {
        eprint("usage: mkdir [-p] path...\n");
        return 2;
    }
    for (int i = 1 + parents; i < argc; i++) {
        int code = parents ? make_parents(argv[i]) : make_folder(argv[i]);
        if (code < 0) {
            fail("mkdir", argv[i], code);
            status = 1;
        }
    }
    return status;
}
