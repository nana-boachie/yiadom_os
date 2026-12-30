#ifndef YIADOM_PROCESS_H
#define YIADOM_PROCESS_H

#include <stdint.h>

struct fs_node;
struct interrupt_frame;

enum {
    PROCESS_NOT_FOUND = -1000, PROCESS_BAD_FILE, PROCESS_NO_MEMORY, PROCESS_TOO_MANY,
    PROCESS_BAD_OUTPUT,
};

struct pipe;

/* A command line such as `a | b < in.txt` is one group: the shell adds
   each program (they start paused), then starts the group in the
   foreground or as a numbered job. */
uint32_t process_group_new(void);
/* 0 or a negative PROCESS_ error. `in`/`out`: pipes, or 0 for the
   terminal. `redirect`: a file for > or >> (the output goes there). */
int process_add(uint32_t group, struct fs_node *cwd, int argc, char **argv, struct pipe *in,
                struct pipe *out, const char *redirect, int append);
void process_group_cancel(uint32_t group); /* undo after an error */
int process_group_start(uint32_t group, int background); /* job number if background */
int process_group_wait(uint32_t group); /* waits in front; the last program's exit code */
int process_group_interrupted(uint32_t group); /* stopped by Ctrl+C */
/* While the shell captures a built-in's output (sh script > file), the
   foreground programs of groups from `group` on are captured too.
   Returns the previous setting, to restore afterwards. */
uint32_t process_capture_from(uint32_t group);
uint32_t process_next_group(void);

/* Called by task_finish for every task that ends. */
struct task;
void process_task_ended(struct task *task);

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
struct terminal;
/* Starts a program on its own, printing in `term`: 0 or a PROCESS_ error. */
int process_launch(const char *command, struct terminal *term);
int process_interrupt(struct terminal *t);
/* A terminal is closing: ends and forgets every program started in it. */
void process_terminal_closed(struct terminal *t);

/* The one-line description of a program built into the kernel, or 0. */
const char *process_program_help(const char *name);

/* Copies the programs built into the kernel into /bin. */
void process_install_programs(void);

#endif
