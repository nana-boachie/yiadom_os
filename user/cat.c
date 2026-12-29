/* cat [file...]: prints files, or what is piped in (ls | cat). */
#include "sys.h"

int main(int argc, char **argv)
{
    char buffer[512];
    int n, status = 0;
    if (argc < 2) {
        while ((n = read_input(buffer, sizeof buffer)) > 0)
            print_bytes(buffer, (size_t)n);
        return 0;
    }
    for (int i = 1; i < argc; i++) {
        char last = '\n';
        int file = file_open(argv[i], READ_ONLY);
        n = file;
        if (file >= 0) {
            while ((n = file_read(file, buffer, sizeof buffer)) > 0) {
                print_bytes(buffer, (size_t)n);
                last = buffer[n - 1];
            }
            file_close(file);
        }
        if (n < 0) {
            fail("cat", argv[i], n);
            status = 1;
        }
        if (last != '\n')
            print("\n");
    }
    return status;
}
