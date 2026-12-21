#ifndef YIADOM_COMMANDS_H
#define YIADOM_COMMANDS_H

/* The shell's built-in commands live in src/rust/commands.rs. */
void commands_start_background(void); /* the status bar task */
void commands_print_banner(void);     /* /etc/motd and a hint */

#endif
