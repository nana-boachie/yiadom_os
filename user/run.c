/* run: starts other programs and waits for them (the spawn and wait calls).
     run hello a , primes 1000          one after another
     run -p primes 9000000 , primes 9000000   at the same time
     run -C /etc ls , cat motd           in another folder (change_folder) */
#include "sys.h"

enum { MOST = 6 };

static void report(const char *command, int code)
{
    print("[run] '");
    print(command);
    print("' ended with ");
    print_num(code);
    print("\n");
}

int main(int argc, char **argv)
{
    static char line[256];
    struct { int pid; const char *command; } started[MOST];
    int first = 1, parallel = 0, count = 0;
    if (first < argc && !strcmp(argv[first], "-C")) {
        const char *folder = argc > 2 ? argv[2] : "";
        int code = change_folder(folder);
        if (code < 0) {
            fail("run", folder, code);
            return 1;
        }
        first += 2; /* the programs it starts begin in that folder too */
    }
    if (first < argc && !strcmp(argv[first], "-p")) {
        parallel = 1;
        first++;
    }
    if (first >= argc) {
        print("usage: run [-C folder] [-p] program args [, program args ...]\n"
              "  Runs each program in turn; -p runs them all at the same time.\n");
        return 1;
    }

    /* The shell split the line into words; join them again, then split on commas. */
    for (int i = first; i < argc; i++) {
        if (strlen(line) + strlen(argv[i]) + 2 > sizeof line) {
            print("run: command line too long\n");
            return 1;
        }
        append(line, sizeof line, argv[i]);
        append(line, sizeof line, " ");
    }
    uint32_t begin = time_ms();
    for (char *command = line, *next; command; command = next) {
        next = strchr(command, ',');
        if (next)
            *next++ = '\0';
        while (*command == ' ')
            command++;
        for (size_t n = strlen(command); n && command[n - 1] == ' ';)
            command[--n] = '\0';
        if (!*command)
            continue;
        int pid = spawn(command, 0);
        if (pid < 0) {
            print("[run] could not start '");
            print(command);
            print("'\n");
            continue;
        }
        print("[run] started '");
        print(command);
        print("' as process ");
        print_num(pid);
        print("\n");
        if (!parallel) {
            report(command, wait_for(pid));
        } else if (count < MOST) {
            started[count].pid = pid;
            started[count++].command = command;
        }
    }
    for (int i = 0; i < count; i++)
        report(started[i].command, wait_for(started[i].pid));
    print("[run] finished in ");
    print_num((int)(time_ms() - begin));
    print(" ms\n");
    return 0;
}
