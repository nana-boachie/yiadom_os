/* sort [-r] [-n] [file]: the lines of a file or the input in order. -n compares them as numbers,
   -r reverses the order. */
#include "sys.h"

/* The number a line starts with (0 if none), for -n. */
static long long leading_number(const char *line)
{
    long long value = 0;
    while (*line == ' ' || *line == '\t')
        line++;
    int negative = *line == '-';
    line += negative;
    for (int digits = 0; is_digit(*line) && digits < 18; digits++)
        value = value * 10 + (*line++ - '0');
    return negative ? -value : value;
}

static int before(const char *a, const char *b, int numeric, int reverse)
{
    int order = 0;
    if (numeric) {
        long long x = leading_number(a), y = leading_number(b);
        order = (x > y) - (x < y);
    }
    if (!order)
        order = strcmp(a, b);
    return reverse ? order > 0 : order < 0;
}

int main(int argc, char **argv)
{
    int reverse = has_flag(argc, argv, "-r"), numeric = has_flag(argc, argv, "-n"), gap = 1;
    char **lines;
    if (!read_from("sort", operand(argc, argv, 0, 0)))
        return 1;
    int count = read_all_lines(&lines);
    if (count < 0) {
        print("sort: not enough memory\n");
        return 1;
    }
    /* Shell sort: short, and quick enough for thousands of lines. */
    while (gap < count / 3)
        gap = gap * 3 + 1;
    for (; gap > 0; gap /= 3) {
        for (int i = gap; i < count; i++) {
            char *line = lines[i];
            int j = i;
            for (; j >= gap && before(line, lines[j - gap], numeric, reverse); j -= gap)
                lines[j] = lines[j - gap];
            lines[j] = line;
        }
    }
    for (int i = 0; i < count; i++) {
        print(lines[i]);
        print("\n");
    }
    return 0;
}
