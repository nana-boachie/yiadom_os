/* grep [-v] [-i] [-c] text: keeps the input lines that contain `text`.
   -v keeps the others, -i ignores upper/lower case, -c only counts them.
   Reads what is piped in (ls /bin | grep r) or a file (grep r < notes). */
#include "sys.h"

int main(int argc, char **argv)
{
    static char line[512];
    const char *text = 0;
    int count = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] != '-' || !argv[i][1])
            text = argv[i];
    }
    if (!text) {
        print("usage: grep [-v] [-i] [-c] text   (input: a | grep text, or grep text < file)\n");
        return 2;
    }
    int invert = has_flag(argc, argv, "-v"), any_case = has_flag(argc, argv, "-i"), count_only = has_flag(argc, argv, "-c");
    while (read_line(line, sizeof line) >= 0) {
        if (contains(line, text, any_case) == invert)
            continue;
        count++;
        if (!count_only) {
            print(line);
            print("\n");
        }
    }
    if (count_only) {
        print_num(count);
        print("\n");
    }
    return !count;
}
