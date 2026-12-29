/* echo text...: prints its arguments. echo "two  spaces" > note.txt */
#include "sys.h"

int main(int argc, char **argv)
{
    print_args(argc, argv, 1);
    print("\n");
    return 0;
}
