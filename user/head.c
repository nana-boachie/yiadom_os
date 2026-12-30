/* head [-n lines] [file]: the first lines of a file or the input (10 unless -n says).
   It stops as soon as it has them: the program feeding it stops too. */
#include "sys.h"

int main(int argc, char **argv)
{
    static char line[512];
    int wanted = 10;
    if (option_num(argc, argv, "-n", &wanted) < 0 || wanted < 0) {
        print("usage: head [-n lines] [file]\n");
        return 2;
    }
    if (!read_from("head", operand(argc, argv, 0, "-n")))
        return 1;
    while (wanted-- > 0 && read_line(line, sizeof line) >= 0) {
        print(line);
        print("\n");
    }
    return 0;
}
