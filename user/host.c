/* host name...: looks up the address of each name through DNS. */
#include "sys.h"

int main(int argc, char **argv)
{
    int status = 0;
    if (argc < 2) {
        eprint("usage: host name...   (e.g. host example.com)\n");
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        uint32_t ip;
        char space[16];
        int result = resolve(argv[i], &ip);
        if (result == 0) {
            print(argv[i]);
            print(" is ");
            print(ip_text(ip, space));
            print("\n");
        } else {
            eprint("host: ");
            eprint(argv[i]);
            eprint(result == -1 ? ": no such name\n" : ": no answer (is the network up? try 'net')\n");
            status = 1;
        }
    }
    return status;
}
