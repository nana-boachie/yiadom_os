#ifndef YIADOM_COMMANDS_H
#define YIADOM_COMMANDS_H

#include <stdint.h>

struct fs_node;

struct command {
    const char *name;
    const char *group;
    const char *usage;
    const char *help;
    void (*run)(int argc, char **argv);
};

extern const struct command shell_commands[];
extern const unsigned shell_command_count;

/* Shared shell state, owned by shell.c. */
extern struct fs_node *shell_cwd;
/* What was piped (or sent with <) into the running built-in, if any. */
extern const char *shell_input;
extern uint32_t shell_input_length;
extern int shell_has_input;
unsigned shell_history_size(void);
const char *shell_history_get(unsigned index); /* 0 = oldest kept */
unsigned shell_history_first_number(void);

void commands_start_background(void);
void commands_print_banner(void);

#endif
