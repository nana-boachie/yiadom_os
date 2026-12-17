#ifndef YIADOM_TASK_H
#define YIADOM_TASK_H

#include <stdint.h>

struct interrupt_frame;
struct terminal;

/* Filled in when a task ends, for whoever started it. */
struct task_wait {
    volatile int done;
    int code;
};

enum task_state { TASK_RUNNING, TASK_READY, TASK_SLEEPING, TASK_BLOCKED, TASK_DEAD };

struct task {
    uint32_t id;
    char name[16];
    enum task_state state;
    uint32_t saved_esp;  /* points at the task's saved interrupt_frame */
    void *stack;         /* 0 for the boot task, which uses the boot stack */
    uint32_t wake_tick;
    uint32_t cpu_ticks;  /* timer ticks spent running */
    uint32_t *page_directory; /* a program's address space; 0 for kernel tasks */
    uint32_t brk;             /* end of a program's heap */
    struct task *waiter;      /* woken when this task ends */
    struct task_wait *wait;
    struct terminal *term;    /* where it prints and reads keys; 0 = the focused one */
    struct task *next;   /* circular list of all tasks */
};

/* Kernel tasks share one address space and run in ring 0. The timer
   preempts them every few ticks; they can also yield, sleep or block. */
void tasks_init(void);
struct task *task_create(const char *name, void (*entry)(void));
/* A ring 3 task in its own address space, created blocked: set its waiter,
   then task_unblock it. It owns `dir` and frees it when it ends. */
struct task *task_create_user(const char *name, uint32_t *dir, uint32_t entry, uint32_t user_esp);
/* Ends a task (any task, even the current one) and reports `code`. */
void task_finish(struct task *task, int code);
struct task *task_current(void);
const char *task_current_name(void);
void task_yield(void);
void task_sleep(uint32_t milliseconds);
void task_block(void);              /* call with interrupts disabled */
void task_unblock(struct task *task);
__attribute__((noreturn)) void task_exit(void);
int task_kill(uint32_t id);

/* Calls a function for every task, with interrupts disabled. */
void task_for_each(void (*visit)(const struct task *task, void *context), void *context);
uint32_t task_count(void);
const char *task_state_name(enum task_state state);

/* Called from interrupt handlers; return the frame to resume. */
struct interrupt_frame *schedule(struct interrupt_frame *frame);
struct interrupt_frame *scheduler_tick(struct interrupt_frame *frame);
struct interrupt_frame *scheduler_wake(struct interrupt_frame *frame);

#endif
