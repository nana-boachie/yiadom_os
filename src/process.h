#ifndef YIADOM_PROCESS_H
#define YIADOM_PROCESS_H

#include <stdint.h>

struct fs_node;
struct interrupt_frame;

enum {
    PROCESS_NOT_FOUND = -1000, PROCESS_BAD_FILE, PROCESS_NO_MEMORY, PROCESS_TOO_MANY,
    PROCESS_BAD_OUTPUT,
};

struct process_options {
    const char *redirect; /* save the program's output to this file, or 0 */
    int append;           /* >> instead of > */
    int background;       /* & : don't wait; it becomes a numbered job */
};

/* Runs a program file (an ELF executable) in ring 3. In the foreground it
   waits and returns the exit code; in the background it returns the job
   number at once. Errors are the negative PROCESS_ values above. */
int process_run(struct fs_node *cwd, int argc, char **argv, const struct process_options *options);

/* Finds a program by name: "x/y" as a path, otherwise /bin/<name>. */
struct fs_node *process_find(struct fs_node *cwd, const char *name);

/* Jobs, for the shell. */
int process_has_news(void);  /* a job ended, wants input, or was orphaned */
void process_report(void);   /* prints that news and forgets ended jobs */
void process_list_jobs(void);
int process_foreground_job(uint32_t job); /* fg (0 = newest): -1 if no such job */
int process_kill_job(uint32_t job);       /* 1 if it was running */

/* int 0x80. eax = call number, ebx/ecx/edx = arguments, eax = result. */
struct interrupt_frame *process_syscall(struct interrupt_frame *frame);

/* A fault in a program (or in the kernel touching a program's memory on its
   behalf). Returns the frame to resume, or 0 if it is not a program fault. */
struct interrupt_frame *process_fault(struct interrupt_frame *frame, const char *what);

/* Ctrl+C: ends the foreground program and the programs it started.
   Returns 1 if there was one. */
int process_interrupt(void);

/* Copies the programs built into the kernel into /bin. */
void process_install_programs(void);

#endif
