/* head [-n lines]: the first lines of the input (10 unless -n says).
   It stops as soon as it has them: the program feeding it stops too. */
#include "sys.h"

int main(int argc, char **argv)
{
    static char line[512];
    int wanted = 10;
    if (option_num(argc, argv, "-n", &wanted) < 0 || wanted < 0) {
        print("usage: head [-n lines]\n");
        return 2;
    }
    while (wanted-- > 0 && read_line(line, sizeof line) >= 0) {
        print(line);
        print("\n");
    }
    return 0;
}
