/* upper [file]: a file or the input in capital letters. echo hello | upper */
#include "sys.h"

int main(int argc, char **argv)
{
    static char line[512];
    if (!read_from("upper", operand(argc, argv, 0, 0)))
        return 1;
    while (read_line(line, sizeof line) >= 0) {
        for (char *c = line; *c; c++) {
            if (*c >= 'a' && *c <= 'z')
                *c = (char)(*c - 32);
        }
        print(line);
        print("\n");
    }
    return 0;
}
