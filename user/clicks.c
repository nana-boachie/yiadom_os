/* clicks [n]: prints where the mouse is each time a button goes down
   (n clicks, 3 by default) - the mouse system call from a program. */
#include "sys.h"

int main(int argc, char **argv)
{
    static const char *const names[] = { "", "left", "right", "buttons", "middle" };
    struct mouse m;
    int wanted = 3;
    if (argc > 1)
        parse_int(argv[1], &wanted);
    if (!mouse_now(&m)) {
        eprint("clicks: no mouse\n");
        return 1;
    }
    print("Click anywhere (Ctrl+C to stop).\n");
    while (wanted > 0) {
        uint32_t before = m.buttons;
        if (!mouse_wait(&m))
            return 1;
        uint32_t pressed = m.buttons & ~before;
        if (!pressed)
            continue;
        wanted--;
        print(pressed <= 4 ? names[pressed] : "buttons");
        print(" click at column ");
        print_num(m.x / 8);
        print(", row ");
        print_num(m.y / 16);
        print("\n");
    }
    return 0;
}
