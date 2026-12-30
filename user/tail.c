/* tail [-n lines] [file]: the last lines of a file or the input (10 unless -n says). */
#include "sys.h"

int main(int argc, char **argv)
{
    int wanted = 10;
    char **lines;
    if (option_num(argc, argv, "-n", &wanted) < 0 || wanted < 0) {
        print("usage: tail [-n lines] [file]\n");
        return 2;
    }
    if (!read_from("tail", operand(argc, argv, 0, "-n")))
        return 1;
    int count = read_all_lines(&lines);
    if (count < 0) {
        print("tail: not enough memory\n");
        return 1;
    }
    for (int i = count > wanted ? count - wanted : 0; i < count; i++) {
        print(lines[i]);
        print("\n");
    }
    return 0;
}
