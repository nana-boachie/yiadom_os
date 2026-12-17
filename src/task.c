#include "task.h"
#include "process.h"
#include "gdt.h"
#include "heap.h"
#include "idt.h"
#include "io.h"
#include "keyboard.h"
#include "kstring.h"
#include "paging.h"
#include "timer.h"

enum { STACK_SIZE = 16384, TIME_SLICE_TICKS = 5 };

static struct task boot_task;
static struct task *current;
static struct task *idle_task;
static uint32_t next_id;
static uint32_t slice;
static int scheduler_ready;

static void idle(void)
{
    for (;;)
        __asm__ volatile("sti; hlt");
}

void tasks_init(void)
{
    boot_task.id = next_id++;
    strlcopy(boot_task.name, "kernel", sizeof boot_task.name);
    boot_task.state = TASK_RUNNING;
    boot_task.next = &boot_task;
    current = &boot_task;
    idle_task = task_create("idle", idle);
    if (!idle_task)
        panic("tasks: cannot create the idle task");
    scheduler_ready = 1;
}

static struct task *new_task(const char *name, uint32_t eip, uint32_t cs, uint32_t user_esp)
{
    struct task *t = kzalloc(sizeof *t);
    void *stack = kmalloc(STACK_SIZE);
    if (!t || !stack) {
        kfree(t);
        kfree(stack);
        return 0;
    }

    /* Build the stack as if the task had been interrupted just before its
       first instruction. The scheduler "returns" into it with iret. */
    uint32_t *sp = (uint32_t *)((uint8_t *)stack + STACK_SIZE);
    if (cs == GDT_USER_CODE) {    /* iret to ring 3 also pops esp and ss */
        *--sp = GDT_USER_DATA;
        *--sp = user_esp;
    } else {
        *--sp = (uint32_t)task_exit; /* return address if entry() returns */
    }
    *--sp = 0x202;                /* eflags: interrupts enabled */
    *--sp = cs;
    *--sp = eip;
    *--sp = 0;                    /* error code */
    *--sp = 0;                    /* vector */
    for (int i = 0; i < 8; ++i)   /* eax..edi for popa */
        *--sp = 0;

    t->stack = stack;
    t->saved_esp = (uint32_t)sp;
    t->state = cs == GDT_USER_CODE ? TASK_BLOCKED : TASK_READY;
    strlcopy(t->name, name, sizeof t->name);

    t->term = current->term; /* a new task prints where its creator does */
    uint32_t flags = irq_save();
    t->id = next_id++;
    t->next = current->next;
    current->next = t;
    irq_restore(flags);
    return t;
}

struct task *task_create(const char *name, void (*entry)(void))
{
    return new_task(name, (uint32_t)entry, GDT_KERNEL_CODE, 0);
}

struct task *task_create_user(const char *name, uint32_t *dir, uint32_t entry, uint32_t user_esp)
{
    struct task *t = new_task(name, entry, GDT_USER_CODE, user_esp);
    if (t)
        t->page_directory = dir;
    return t;
}

void task_finish(struct task *t, int code)
{
    uint32_t flags = irq_save();
    if (t->state != TASK_DEAD) {
        t->state = TASK_DEAD;
        keyboard_forget(t);
        process_task_ended(t);
        /* Tasks that would wake t when they end now wake t's waiter. */
        for (struct task *x = t->next; x != t; x = x->next)
            if (x->waiter == t)
                x->waiter = t->waiter;
        if (t->wait) {
            t->wait->code = code;
            t->wait->done = 1;
            if (t->waiter) /* a task can be watched without anyone waiting on it */
                task_unblock(t->waiter);
        }
    }
    irq_restore(flags);
}

struct task *task_current(void)
{
    return current;
}

const char *task_current_name(void)
{
    return current ? current->name : "boot";
}

/* Remove dead tasks. Never the current one: we are still on its stack. */
static void reap(void)
{
    struct task *prev = current;
    struct task *t = current->next;
    while (t != current) {
        if (t->state == TASK_DEAD) {
            prev->next = t->next;
            if (t->page_directory)
                paging_free_directory(t->page_directory);
            kfree(t->stack);
            kfree(t);
            t = prev->next;
        } else {
            prev = t;
            t = t->next;
        }
    }
}

struct interrupt_frame *schedule(struct interrupt_frame *frame)
{
    if (!scheduler_ready)
        return frame;

    current->saved_esp = (uint32_t)frame;
    if (current->state == TASK_RUNNING)
        current->state = TASK_READY;
    reap();

    uint32_t now = timer_ticks();
    struct task *chosen = 0;
    struct task *t = current->next;
    for (int lap = 0; lap < 2 && !chosen; ++lap) {
        do {
            if (t->state == TASK_SLEEPING && (int32_t)(now - t->wake_tick) >= 0)
                t->state = TASK_READY;
            if (t->state == TASK_READY && t != idle_task) {
                chosen = t;
                break;
            }
            t = t->next;
        } while (t != current->next);
    }
    if (!chosen)
        chosen = idle_task;

    slice = 0;
    chosen->state = TASK_RUNNING;
    current = chosen;
    paging_switch(chosen->page_directory);
    if (chosen->stack)
        gdt_set_kernel_stack((uint32_t)chosen->stack + STACK_SIZE);
    return (struct interrupt_frame *)chosen->saved_esp;
}

struct interrupt_frame *scheduler_tick(struct interrupt_frame *frame)
{
    if (!scheduler_ready)
        return frame;
    current->cpu_ticks++;
    /* The idle task gives way at once; others run for a full time slice. */
    if (current == idle_task || ++slice >= TIME_SLICE_TICKS)
        return schedule(frame);
    return frame;
}

struct interrupt_frame *scheduler_wake(struct interrupt_frame *frame)
{
    return current == idle_task ? schedule(frame) : frame;
}

void task_yield(void)
{
    __asm__ volatile("int $48" : : : "memory");
}

void task_sleep(uint32_t milliseconds)
{
    uint32_t ticks = milliseconds / (1000 / TIMER_HZ);
    if (!ticks)
        ticks = 1;
    uint32_t flags = irq_save();
    current->wake_tick = timer_ticks() + ticks;
    current->state = TASK_SLEEPING;
    task_yield();
    irq_restore(flags);
}

void task_block(void)
{
    current->state = TASK_BLOCKED;
    task_yield();
}

void task_unblock(struct task *task)
{
    if (task->state == TASK_BLOCKED)
        task->state = TASK_READY;
}

void task_exit(void)
{
    __asm__ volatile("cli");
    task_finish(current, 0);
    task_yield();
    for (;;)
        __asm__ volatile("hlt");
}

int task_kill(uint32_t id)
{
    uint32_t flags = irq_save();
    int found = 0;
    struct task *t = current;
    do {
        if (t->id == id && t != current && t != &boot_task && t != idle_task &&
            t->state != TASK_DEAD) {
            task_finish(t, -9);
            found = 1;
            break;
        }
        t = t->next;
    } while (t != current);
    irq_restore(flags);
    return found;
}

void task_for_each(void (*visit)(const struct task *task, void *context), void *context)
{
    uint32_t flags = irq_save();
    const struct task *t = &boot_task;
    do {
        if (t->state != TASK_DEAD)
            visit(t, context);
        t = t->next;
    } while (t != &boot_task);
    irq_restore(flags);
}

uint32_t task_count(void)
{
    uint32_t n = 0;
    uint32_t flags = irq_save();
    const struct task *t = &boot_task;
    do {
        if (t->state != TASK_DEAD)
            ++n;
        t = t->next;
    } while (t != &boot_task);
    irq_restore(flags);
    return n;
}

const char *task_state_name(enum task_state state)
{
    switch (state) {
    case TASK_RUNNING: return "running";
    case TASK_READY: return "ready";
    case TASK_SLEEPING: return "sleeping";
    case TASK_BLOCKED: return "blocked";
    case TASK_DEAD: return "dead";
    }
    return "?";
}
