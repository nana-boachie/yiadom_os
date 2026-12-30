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
/* The shell's current folder, in the caller's terminal. */
struct fs_node **shell_cwd_slot(void);
#define shell_cwd (*shell_cwd_slot())
unsigned shell_history_size(void);
const char *shell_history_get(unsigned index); /* 0 = oldest kept */
unsigned shell_history_first_number(void);

/* Built-ins that live in shell.c (they need its variables and lines). */
void shell_cmd_sh(int argc, char **argv);
void shell_cmd_set(int argc, char **argv);
void shell_cmd_exit(int argc, char **argv);

void commands_start_background(void);
void commands_print_banner(void);
void commands_power_off(int restart); /* saves the files first; doesn't return */

#endif
