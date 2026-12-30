/* grep [-v] [-i] [-c] text [file]: keeps the lines that contain `text`.
   -v keeps the others, -i ignores upper/lower case, -c only counts them.
   Reads what is piped in (ls /bin | grep r) or a file (grep r notes). */
#include "sys.h"

int main(int argc, char **argv)
{
    static char line[512];
    const char *text = operand(argc, argv, 0, 0);
    int count = 0;
    if (!text) {
        print("usage: grep [-v] [-i] [-c] text [file]   (or: a | grep text)\n");
        return 2;
    }
    if (!read_from("grep", operand(argc, argv, 1, 0)))
        return 2;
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
