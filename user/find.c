/* find [folder] [text]: lists every path under a folder (default: here)
   whose name contains `text`, e.g. find / .txt */
#include "sys.h"

static int found;

static void walk(const char *folder, const char *text, int depth)
{
    struct entry entry;
    char path[PATH_SIZE];
    int handle = file_open(folder, READ_ONLY);
    if (handle < 0)
        return;
    while (folder_next(handle, &entry)) {
        join_path(path, folder, entry.name);
        if (strstr(entry.name, text)) {
            print(path);
            print(entry.is_folder ? "/\n" : "\n");
            found++;
        }
        if (entry.is_folder && depth < 16)
            walk(path, text, depth + 1);
    }
    file_close(handle);
}

int main(int argc, char **argv)
{
    char here[PATH_SIZE];
    struct entry entry;
    current_folder(here);
    const char *folder = argc > 1 ? argv[1] : here;
    int code = get_info(folder, &entry);
    if (code >= 0 && !entry.is_folder)
        code = NOT_FOLDER;
    if (code < 0) {
        fail("find", folder, code);
        return 1;
    }
    walk(folder, argc > 2 ? argv[2] : "", 0);
    return !found;
}
