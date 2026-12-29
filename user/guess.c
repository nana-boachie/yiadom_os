/* guess: a number-guessing game that reads what you type. */
#include "sys.h"

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    char line[32];
    int guess, tries = 0;
    /* The time since boot is unpredictable enough to pick the number. */
    uint32_t seed = (time_ms() * 2654435761u) ^ my_pid() << 16;
    seed ^= seed >> 13;
    int secret = (int)(seed % 100) + 1;

    print("I'm thinking of a number from 1 to 100. Type q to give up.\n");
    for (;;) {
        print("Your guess: ");
        if (read_line(line, sizeof line) < 0 || !strcmp(line, "q")) {
            print("It was ");
            print_num(secret);
            print(". Bye!\n");
            return 1;
        }
        if (!parse_int(line, &guess) || guess < 1 || guess > 100) {
            print("Please type a number from 1 to 100.\n");
            continue;
        }
        tries++;
        if (guess == secret)
            break;
        print(guess < secret ? "Higher.\n" : "Lower.\n");
    }
    print("Correct! You got it in ");
    print_num(tries);
    print(tries == 1 ? " try.\n" : " tries.\n");
    return 0;
}
