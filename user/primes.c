/* primes [-l] [limit]: counts primes with a sieve. A busy program: the
   timer still preempts it, so the status bar keeps ticking while it runs.
   -l lists every prime, one per line, for pipes: primes -l 100 | tail -n 3 */
#include "sys.h"

int main(int argc, char **argv)
{
    int list = has_flag(argc, argv, "-l"), limit = 1000000, count = 0, largest = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-l") && !parse_int(argv[i], &limit))
            limit = 0;
    }
    if (limit < 2 || limit > 20000000) {
        print("usage: primes [-l] [limit from 2 to 20000000]\n");
        return 2;
    }

    /* One byte per number, from fresh memory (zeroed = "maybe prime"). */
    uint8_t *composite = alloc((size_t)limit + 1);
    if (!composite) {
        print("primes: not enough memory\n");
        return 1;
    }
    uint32_t start = time_ms();
    for (int i = 2; i * i <= limit; i++) {
        if (composite[i])
            continue;
        for (int multiple = i * i; multiple <= limit; multiple += i)
            composite[multiple] = 1;
    }
    for (int n = 2; n <= limit; n++) {
        if (composite[n])
            continue;
        count++;
        largest = n;
        if (list) {
            print_num(n);
            print("\n");
        }
    }
    if (list)
        return 0;
    uint32_t elapsed = time_ms() - start;
    print("There are ");
    print_num(count);
    print(" primes up to ");
    print_num(limit);
    print("; the largest is ");
    print_num(largest);
    print(". Took ");
    print_num((int)elapsed);
    print(" ms.\n");
    return 0;
}
