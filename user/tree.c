/* tree [path]: a folder and everything inside it, as a tree. */
#include "sys.h"

static int folders, files, bytes;
static char indent[65];

static void walk(const char *path, int depth)
{
    struct entry entry, next;
    int folder = file_open(path, READ_ONLY);
    if (folder < 0)
        return;
    int have = folder_next(folder, &entry);
    while (have) {
        /* Look one ahead to know whether this is the last entry. */
        int more = folder_next(folder, &next);
        print_bytes(indent, (size_t)depth * 4);
        print(more ? "|-- " : "`-- ");
        if (entry.is_folder) {
            folders++;
            set_color(0x09);
            print(entry.name);
            print("/\n");
            set_color(0x07);
            if (depth < 15) {
                char child[PATH_SIZE];
                memcpy(indent + depth * 4, more ? "|   " : "    ", 4);
                join_path(child, path, entry.name);
                walk(child, depth + 1);
            }
        } else {
            files++;
            bytes += (int)entry.size;
            print(entry.name);
            print(" (");
            print_num((int)entry.size);
            print(" bytes)\n");
        }
        entry = next;
        have = more;
    }
    file_close(folder);
}

int main(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : ".";
    struct entry entry;
    int code = get_info(path, &entry);
    if (code < 0) {
        fail("tree", path, code);
        return 1;
    }
    print(path);
    print("\n");
    if (!entry.is_folder)
        return 0;
    walk(path, 0);
    print("\n");
    print_num(folders);
    print(" folders, ");
    print_num(files);
    print(" files, ");
    print_num(bytes);
    print(" bytes\n");
    return 0;
}
