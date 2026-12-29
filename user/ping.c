/* ping host [count]: sends echo requests and times the replies. */
#include "sys.h"

int main(int argc, char **argv)
{
    int count = 4, replies = 0;
    uint32_t ip;
    char space[16];
    if (argc < 2) {
        eprint("usage: ping host [count]   (e.g. ping 10.0.2.2)\n");
        return 2;
    }
    if (argc > 2)
        parse_int(argv[2], &count);
    count = count < 1 ? 1 : count > 1000 ? 1000 : count;
    if (resolve(argv[1], &ip) != 0) {
        eprint("ping: can't find that host\n");
        return 1;
    }
    for (int i = 1; i <= count; i++) {
        uint32_t started = time_ms();
        print("seq ");
        print_num(i);
        int ms = ping(ip, (uint32_t)i, 2000);
        if (ms < 0) {
            print(": no reply\n");
        } else {
            replies++;
            print(": reply from ");
            print(ip_text(ip, space));
            print(" in ");
            print_num(ms);
            print(" ms\n");
        }
        uint32_t spent = time_ms() - started;
        if (i < count && spent < 1000)
            sleep_ms(1000 - spent);
    }
    print_num(count);
    print(" sent, ");
    print_num(replies);
    print(" replies\n");
    return !replies;
}
