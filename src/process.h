#ifndef YIADOM_PROCESS_H
#define YIADOM_PROCESS_H

#include <stdint.h>

struct fs_node;
struct interrupt_frame;

/* Runs a program file (an ELF executable) in ring 3 and waits for it.
   Returns its exit code, or PROCESS_NOT_FOUND / PROCESS_BAD_FILE /
   PROCESS_NO_MEMORY if it could not start. */
enum { PROCESS_NOT_FOUND = -1000, PROCESS_BAD_FILE, PROCESS_NO_MEMORY };
int process_run(struct fs_node *cwd, const char *path, int argc, char **argv);

/* Finds a program by name: "x/y" as a path, otherwise /bin/<name>. */
struct fs_node *process_find(struct fs_node *cwd, const char *name);

/* int 0x80. eax = call number, ebx/ecx/edx = arguments, eax = result. */
struct interrupt_frame *process_syscall(struct interrupt_frame *frame);

/* A fault in a program (or in the kernel touching a program's memory on its
   behalf). Returns the frame to resume, or 0 if it is not a program fault. */
struct interrupt_frame *process_fault(struct interrupt_frame *frame, const char *what);

/* Ctrl+C: ends the foreground program. Returns 1 if there was one. */
int process_interrupt(void);

/* Copies the programs built into the kernel into /bin. */
void process_install_programs(void);

#endif
