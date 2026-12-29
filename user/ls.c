/* ls [path...]: lists folders (folders in blue) or shows files. */
#include "sys.h"

static void show(const struct entry *entry)
{
    if (entry->is_folder) {
        set_color(0x09);
        print("  ");
        print(entry->name);
        print("/\n");
        set_color(0x07);
    } else {
        print("  ");
        print_left(entry->name, 30);
        print(" ");
        print_num_right((int)entry->size, 8);
        print(" bytes\n");
    }
}

static int list(const char *path, int heading)
{
    struct entry entry;
    int any = 0, folder = get_info(path, &entry);
    if (folder >= 0 && !entry.is_folder) {
        show(&entry);
        return 0;
    }
    if (folder >= 0)
        folder = file_open(path, READ_ONLY);
    if (folder < 0) {
        fail("ls", path, folder);
        return 1;
    }
    if (heading) {
        print(path);
        print(":\n");
    }
    while (folder_next(folder, &entry)) {
        show(&entry);
        any = 1;
    }
    file_close(folder);
    if (!any)
        print("  (empty)\n");
    return 0;
}

int main(int argc, char **argv)
{
    int status = 0;
    if (argc < 2)
        return list(".", 0);
    for (int i = 1; i < argc; i++)
        status |= list(argv[i], argc > 2);
    return status;
}
