/* hello: proves programs work. Prints its process ID and arguments. */
#include "sys.h"

int main(int argc, char **argv)
{
    print("Hello from C, running in ring 3 as process ");
    print_num((int)my_pid());
    print(".\n");
    if (argc > 1) {
        print("You gave me ");
        print_num(argc - 1);
        print(" argument(s):");
        for (int i = 1; i < argc; i++) {
            print(" [");
            print(argv[i]);
            print("]");
        }
        print("\n");
    }
    return 0;
}
