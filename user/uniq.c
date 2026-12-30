/* uniq [-c] [file]: drops a line when it repeats the one before (sort first to
   drop all repeats). -c puts how many times each line came first. */
#include "sys.h"

static char previous[512], line[512];

int main(int argc, char **argv)
{
    int counts = has_flag(argc, argv, "-c"), times = 0, more;
    if (!read_from("uniq", operand(argc, argv, 0, 0)))
        return 1;
    do {
        more = read_line(line, sizeof line) >= 0;
        if (more && times && !strcmp(line, previous)) {
            times++;
            continue;
        }
        if (times) {
            if (counts) {
                print_num(times);
                print(" ");
            }
            print(previous);
            print("\n");
        }
        memcpy(previous, line, sizeof line);
        times = 1;
    } while (more);
    return 0;
}
