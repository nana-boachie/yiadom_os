#include "process.h"
#include "console.h"
#include "fs.h"
#include "heap.h"
#include "idt.h"
#include "io.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "paging.h"
#include "pmm.h"
#include "task.h"
#include "timer.h"

enum {
    STACK_PAGES = 8,                 /* 32 KiB of stack per program */
    STACK_BOTTOM = USER_TOP - STACK_PAGES * PAGE_SIZE,
    HEAP_LIMIT = STACK_BOTTOM - 0x100000, /* a 1 MiB gap catches overflows */
};
enum { MAX_ARGS = 16, MAX_PROCESSES = 7 /* one less than the page directories */ };

enum {
    SYS_EXIT, SYS_WRITE, SYS_READ_LINE, SYS_GET_KEY, SYS_SLEEP, SYS_TIME,
    SYS_GETPID, SYS_SBRK, SYS_READ_FILE, SYS_WRITE_FILE, SYS_APPEND_FILE,
    SYS_SPAWN, SYS_WAIT,
};

/* The programs built into the kernel image (see build.ps1). */
struct builtin_program {
    const char *name;
    const uint8_t *data;
    uint32_t size;
};
extern const struct builtin_program builtin_programs[];
extern const uint32_t builtin_program_count;

struct elf_header {
    uint8_t ident[16];
    uint16_t type, machine;
    uint32_t version, entry, phoff, shoff, flags;
    uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};

struct elf_segment {
    uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};

/* A running program, or one that ended and has not been collected yet. */
struct process {
    struct task *task;          /* 0 when the slot is free */
    uint32_t pid;               /* the task id */
    uint32_t parent;            /* pid of the program that started it; 0 = shell */
    struct task_wait wait;
    uint8_t job;                /* shell job number, 0 if it is not a job */
    uint8_t held;               /* the shell is waiting for it in the foreground */
    uint8_t wants_input;        /* blocked until it reaches the foreground */
    uint8_t input_announced;
    uint8_t out_failed;
    char name[16];
    char cwd[FS_PATH_MAX];
    char redirect[FS_PATH_MAX]; /* absolute path for > or >>, "" for none */
    char *out;                  /* output collected for `redirect` */
    uint32_t out_length, out_capacity;
};

static struct process processes[MAX_PROCESSES];
static struct process *foreground; /* gets the keyboard; its children too */
static struct task *shell_task;

static int user_range(uint32_t address, uint32_t length)
{
    return address >= USER_BASE && address <= USER_TOP && length <= USER_TOP - address;
}

static uint32_t page_up(uint32_t address)
{
    return (address + PAGE_SIZE - 1) & ~(uint32_t)(PAGE_SIZE - 1);
}

/* Maps zeroed pages covering [start, end). */
static int map_range(uint32_t *dir, uint32_t start, uint32_t end)
{
    for (uint32_t page = start & ~(uint32_t)(PAGE_SIZE - 1); page < end; page += PAGE_SIZE)
        if (!paging_physical(dir, page) && !paging_map_user(dir, page, 1))
            return 0;
    return 1;
}

/* Copies into another address space through the 1:1 map of RAM. */
static void copy_out(uint32_t *dir, uint32_t address, const void *source, uint32_t length)
{
    const uint8_t *from = source;
    while (length) {
        uint32_t chunk = PAGE_SIZE - (address & (PAGE_SIZE - 1));
        if (chunk > length)
            chunk = length;
        memcpy((void *)paging_physical(dir, address), from, chunk);
        address += chunk;
        from += chunk;
        length -= chunk;
    }
}

/* Loads an ELF executable. Returns its entry point, or 0 with *error set. */
static uint32_t load_elf(uint32_t *dir, const struct fs_node *file, uint32_t *brk, int *error)
{
    const struct elf_header *h = (const void *)file->data;
    *error = PROCESS_BAD_FILE;
    if (file->size < sizeof *h || memcmp(h->ident, "\177ELF\1\1", 6) || h->type != 2 ||
        h->machine != 3 || h->phentsize != sizeof(struct elf_segment) ||
        h->phoff > file->size || h->phnum > (file->size - h->phoff) / sizeof(struct elf_segment) ||
        !user_range(h->entry, 1) || h->entry >= HEAP_LIMIT)
        return 0;

    *brk = USER_BASE;
    const struct elf_segment *s = (const void *)(file->data + h->phoff);
    for (uint32_t i = 0; i < h->phnum; ++i, ++s) {
        if (s->type != 1) /* PT_LOAD */
            continue;
        if (s->filesz > s->memsz || s->offset > file->size ||
            s->filesz > file->size - s->offset || !user_range(s->vaddr, s->memsz) ||
            s->vaddr + s->memsz > HEAP_LIMIT)
            return 0;
        if (!map_range(dir, s->vaddr, s->vaddr + s->memsz)) {
            *error = PROCESS_NO_MEMORY;
            return 0;
        }
        copy_out(dir, s->vaddr, file->data + s->offset, s->filesz);
        if (s->vaddr + s->memsz > *brk)
            *brk = s->vaddr + s->memsz;
    }
    *brk = page_up(*brk);
    return h->entry;
}

/* Puts the arguments on the new stack the way a C function would receive
   _start(int argc, char **argv). Returns the initial stack pointer. */
static uint32_t push_arguments(uint32_t *dir, int argc, char **argv)
{
    uint32_t sp = USER_TOP;
    uint32_t pointers[MAX_ARGS + 1];
    if (argc > (int)MAX_ARGS)
        argc = MAX_ARGS;
    for (int i = argc - 1; i >= 0; --i) {
        uint32_t length = (uint32_t)strlen(argv[i]) + 1;
        sp -= length;
        copy_out(dir, sp, argv[i], length);
        pointers[i] = sp;
    }
    pointers[argc] = 0;
    sp &= ~3u;
    sp -= (uint32_t)(argc + 1) * 4;
    copy_out(dir, sp, pointers, (uint32_t)(argc + 1) * 4);
    uint32_t frame[3] = {0, (uint32_t)argc, sp}; /* return address, argc, argv */
    /* The i386 ABI expects esp + 4 to be a multiple of 16 on entry. */
    sp = (sp & ~15u) - 8 - sizeof frame;
    copy_out(dir, sp, frame, sizeof frame);
    return sp;
}

struct fs_node *process_find(struct fs_node *cwd, const char *name)
{
    if (strchr(name, '/'))
        return fs_lookup(cwd, name);
    char path[FS_NAME_MAX + 8];
    ksnprintf(path, sizeof path, "/bin/%s", name);
    return fs_lookup(cwd, path);
}

/* ---- the process table ------------------------------------------------- */

static struct process *by_pid(uint32_t pid)
{
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (processes[i].task && processes[i].pid == pid)
            return &processes[i];
    return 0;
}

static int running(const struct process *p)
{
    return p && p->task && !p->wait.done;
}

/* The program that started p, if it is still running. */
static struct process *parent_of(const struct process *p)
{
    struct process *q = p->parent ? by_pid(p->parent) : 0;
    return running(q) ? q : 0;
}

static int in_foreground(const struct process *p)
{
    for (; p; p = parent_of(p))
        if (p == foreground)
            return 1;
    return 0;
}

static void release(struct process *p)
{
    kfree(p->out);
    memset(p, 0, sizeof *p);
}

/* A slot can be reused once nobody will ask about its program again. */
static int reusable(const struct process *p)
{
    return !p->task || (p->wait.done && !p->job && !p->held && !parent_of(p));
}

static uint8_t new_job_number(void)
{
    for (uint8_t n = 1;; ++n) {
        int used = 0;
        for (int i = 0; i < MAX_PROCESSES; ++i)
            used |= processes[i].task && processes[i].job == n;
        if (!used)
            return n;
    }
}

/* Loads a program into a free slot. It starts blocked: unblock it once the
   slot is filled in. Interrupts stay off so two starters can't race. */
static struct process *start(const char *cwd, struct fs_node *file, int argc, char **argv,
                             uint32_t parent, struct task *waiter, int *error)
{
    uint32_t flags = irq_save();
    struct process *p = 0;
    for (int i = 0; i < MAX_PROCESSES && !p; ++i)
        if (reusable(&processes[i]))
            p = &processes[i];
    *error = PROCESS_TOO_MANY;
    uint32_t *dir = p ? paging_new_directory() : 0;
    if (p && !dir)
        *error = PROCESS_NO_MEMORY;

    uint32_t brk = 0, entry = dir ? load_elf(dir, file, &brk, error) : 0;
    if (entry && !map_range(dir, STACK_BOTTOM, USER_TOP)) {
        entry = 0;
        *error = PROCESS_NO_MEMORY;
    }
    struct task *t = 0;
    if (entry) {
        t = task_create_user(file->name, dir, entry, push_arguments(dir, argc, argv));
        *error = PROCESS_NO_MEMORY;
    }
    if (!t) {
        if (dir)
            paging_free_directory(dir);
        irq_restore(flags);
        return 0;
    }
    release(p);
    p->task = t;
    p->pid = t->id;
    p->parent = parent;
    strlcopy(p->name, file->name, sizeof p->name);
    strlcopy(p->cwd, cwd, sizeof p->cwd);
    t->brk = brk;
    t->wait = &p->wait;
    t->waiter = waiter;
    irq_restore(flags);
    return p;
}

/* Ends p and everything it started (children first). */
static void kill_tree(struct process *p, int code)
{
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (running(&processes[i]) && processes[i].parent == p->pid)
            kill_tree(&processes[i], code);
    task_finish(p->task, code);
}

/* ---- output for > and >> ---------------------------------------------- */

static struct process *output_owner(struct process *p)
{
    for (; p; p = parent_of(p))
        if (p->redirect[0])
            return p;
    return 0;
}

static void collect(struct process *p, char c)
{
    if (p->out_failed)
        return;
    if (p->out_length == p->out_capacity) {
        uint32_t capacity = p->out_capacity ? p->out_capacity * 2 : 256;
        char *grown = kmalloc(capacity);
        if (!grown) {
            p->out_failed = 1;
            return;
        }
        if (p->out_length)
            memcpy(grown, p->out, p->out_length);
        kfree(p->out);
        p->out = grown;
        p->out_capacity = capacity;
    }
    p->out[p->out_length++] = c;
}

/* Checks the file for > or >> and empties it for >. Fills `path` with its
   absolute path: the output is added there when the program ends. */
static int open_output(struct fs_node *cwd, const char *name, int append, char *path)
{
    struct fs_node *file = fs_lookup(cwd, name);
    if (!file && fs_create(cwd, name, 0, &file) != FS_OK)
        return 0;
    if (file->is_dir || (!append && fs_write(file, "", 0, 0) != FS_OK))
        return 0;
    fs_path(file, path, FS_PATH_MAX);
    return 1;
}

static void save_output(struct process *p)
{
    if (!p->redirect[0])
        return;
    struct fs_node *file = fs_lookup(0, p->redirect);
    int result = FS_OK;
    if (!file)
        result = fs_create(0, p->redirect, 0, &file);
    if (result == FS_OK)
        result = file->is_dir ? FS_IS_DIR : fs_write(file, p->out, p->out_length, 1);
    if (p->out_failed)
        result = FS_NO_MEMORY;
    if (result != FS_OK)
        kprintf("%s: %s\n", p->redirect, fs_error(result));
}

/* ---- foreground and jobs ------------------------------------------------ */

/* Gives p the keyboard and waits for it to end. */
static int wait_in_front(struct process *p)
{
    uint32_t flags = irq_save();
    p->held = 1;
    p->job = 0;
    foreground = p;
    if (!p->wait.done)
        task_unblock(p->task);
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (running(&processes[i]) && processes[i].wants_input && in_foreground(&processes[i]))
            task_unblock(processes[i].task);
    while (!p->wait.done)
        task_block();
    foreground = 0;
    irq_restore(flags);
    int code = p->wait.code;
    save_output(p);
    release(p);
    return code;
}

int process_run(struct fs_node *cwd, int argc, char **argv, const struct process_options *o)
{
    shell_task = task_current();
    struct fs_node *file = process_find(cwd, argv[0]);
    if (!file || file->is_dir)
        return PROCESS_NOT_FOUND;
    char output[FS_PATH_MAX];
    output[0] = 0;
    if (o->redirect && !open_output(cwd, o->redirect, o->append, output))
        return PROCESS_BAD_OUTPUT;
    char where[FS_PATH_MAX];
    fs_path(cwd, where, sizeof where);

    int error;
    struct process *p = start(where, file, argc, argv, 0, shell_task, &error);
    if (!p)
        return error;
    strlcopy(p->redirect, output, sizeof p->redirect);
    if (!o->background)
        return wait_in_front(p);
    p->job = new_job_number();
    kprintf("[%u] %s started (process %u)\n", p->job, p->name, p->pid);
    task_unblock(p->task);
    return p->job;
}

int process_interrupt(void)
{
    if (!running(foreground))
        return 0;
    kprintf("^C\n");
    kill_tree(foreground, 130);
    return 1;
}

/* Job `number`, or the newest job for 0. */
static struct process *job(uint32_t number)
{
    struct process *found = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->task && p->job && (number ? p->job == number : !found || p->job > found->job))
            found = p;
    }
    return found;
}

static struct process *root_of(struct process *p)
{
    for (struct process *up; (up = parent_of(p));)
        p = up;
    return p;
}

int process_has_news(void)
{
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->task && ((p->job && p->wait.done) || (p->parent && !parent_of(p)) ||
                        (running(p) && p->wants_input && !p->input_announced)))
            return 1;
    }
    return 0;
}

static const char *ending(int code)
{
    static char text[16];
    if (code == 0)
        return "Done";
    if (code == -9)
        return "Killed";
    if (code < 0)
        return "Crashed";
    ksnprintf(text, sizeof text, "Exit %d", code);
    return text;
}

void process_report(void)
{
    /* Programs whose parent ended become jobs of their own. */
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (!p->task || !p->parent || parent_of(p))
            continue;
        uint32_t flags = irq_save();
        p->parent = 0;
        int alive = !p->wait.done;
        if (alive)
            p->task->waiter = shell_task;
        irq_restore(flags);
        if (!alive) {
            release(p);
            continue;
        }
        p->job = new_job_number();
        kprintf("[%u] %s keeps running in the background (process %u)\n", p->job, p->name, p->pid);
    }
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->task && p->job && p->wait.done) {
            kprintf("[%u] %s  %s\n", p->job, ending(p->wait.code), p->name);
            save_output(p);
            release(p);
        } else if (running(p) && p->wants_input && !p->input_announced) {
            p->input_announced = 1;
            uint32_t number = root_of(p)->job;
            kprintf("[%u] %s is waiting for input: type fg %u\n", number, p->name, number);
        }
    }
}

void process_list_jobs(void)
{
    int any = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        const struct process *p = &processes[i];
        if (!p->task || !p->job)
            continue;
        any = 1;
        const char *state = p->wait.done ? ending(p->wait.code)
                            : p->wants_input ? "Waiting for input" : "Running";
        kprintf("[%u] %s  %s (process %u)\n", p->job, state, p->name, p->pid);
    }
    if (!any)
        kprintf("No background programs. Start one with: program &\n");
}

int process_foreground_job(uint32_t number)
{
    struct process *p = job(number);
    if (!p)
        return -1;
    kprintf("%s\n", p->name);
    p->input_announced = 0;
    return wait_in_front(p);
}

int process_kill_job(uint32_t number)
{
    uint32_t flags = irq_save();
    struct process *p = job(number);
    int alive = running(p);
    if (alive)
        kill_tree(p, -9);
    irq_restore(flags);
    return alive;
}

/* ---- system calls ------------------------------------------------------ */

/* A background program that wants the keyboard waits for fg. */
static void wait_for_terminal(struct process *me)
{
    while (!in_foreground(me)) {
        me->wants_input = 1;
        if (shell_task)
            task_unblock(shell_task);
        task_block();
    }
    me->wants_input = 0;
    me->input_announced = 0;
}

static int32_t read_line(char *buffer, uint32_t capacity)
{
    uint32_t length = 0;
    for (;;) {
        int key = keyboard_getkey();
        if (key == '\n') {
            console_putc('\n');
            return (int32_t)length;
        }
        if (key == '\b' && length) {
            --length;
            console_write("\b \b");
        } else if (key >= ' ' && key < 127 && length < capacity) {
            buffer[length++] = (char)key;
            console_putc((char)key);
        }
    }
}

/* A NUL-terminated path from the program, or 0 if it is not valid. */
static const char *user_path(uint32_t address)
{
    for (uint32_t i = 0; i < 256; ++i) {
        if (!user_range(address + i, 1))
            return 0;
        if (!*(const char *)(address + i))
            return (const char *)address;
    }
    return 0;
}

/* The program's current folder (the root if it has been removed). */
static struct fs_node *folder(const struct process *p)
{
    struct fs_node *dir = fs_lookup(0, p->cwd);
    return dir && dir->is_dir ? dir : fs_root();
}

static int32_t spawn(struct process *me, uint32_t text, uint32_t length)
{
    char line[256];
    char *argv[MAX_ARGS];
    int argc = 0;
    if (!user_range(text, length) || length >= sizeof line)
        return -1;
    memcpy(line, (const void *)text, length);
    line[length] = 0;
    for (char *c = line; *c && argc < MAX_ARGS;) {
        while (*c == ' ')
            *c++ = 0;
        if (!*c)
            break;
        argv[argc++] = c;
        while (*c && *c != ' ')
            ++c;
    }
    struct fs_node *file = argc ? process_find(folder(me), argv[0]) : 0;
    if (!file || file->is_dir)
        return -1;
    int error;
    struct process *child = start(me->cwd, file, argc, argv, me->pid, task_current(), &error);
    if (!child)
        return -1;
    task_unblock(child->task);
    return (int32_t)child->pid;
}

static int32_t wait_child(struct process *me, uint32_t pid)
{
    struct process *child = by_pid(pid);
    if (!child || child->parent != me->pid)
        return -1;
    while (!child->wait.done)
        task_block();
    int32_t code = child->wait.code;
    release(child);
    return code;
}

static int32_t save_file(struct process *me, uint32_t path_address, uint32_t data, uint32_t length, int append)
{
    const char *path = user_path(path_address);
    if (!path || !user_range(data, length))
        return -1;
    struct fs_node *file = fs_lookup(folder(me), path);
    if (!file && fs_create(folder(me), path, 0, &file) != FS_OK)
        return -1;
    if (file->is_dir)
        return -1;
    /* Copy first: a bad buffer then faults before the file is touched. */
    char *copy = kmalloc(length ? length : 1);
    if (!copy)
        return -1;
    memcpy(copy, (const void *)data, length);
    int result = fs_write(file, copy, length, append);
    kfree(copy);
    return result == FS_OK ? (int32_t)length : -1;
}

static int32_t grow_heap(struct task *t, int32_t increment)
{
    uint32_t old = t->brk;
    if (increment <= 0)
        return (int32_t)old;
    if ((uint32_t)increment > HEAP_LIMIT - old ||
        !map_range(t->page_directory, old, old + (uint32_t)increment))
        return -1;
    t->brk = old + (uint32_t)increment;
    return (int32_t)old;
}

struct interrupt_frame *process_syscall(struct interrupt_frame *frame)
{
    struct task *self = task_current();
    struct process *me = by_pid(self->id);
    uint32_t a = frame->ebx, b = frame->ecx, c = frame->edx;
    int32_t result = -1;
    if (!me) { /* cannot happen: every program has a slot */
        task_finish(self, -1);
        return schedule(frame);
    }

    switch (frame->eax) {
    case SYS_EXIT:
        task_finish(self, (int)a);
        return schedule(frame);
    case SYS_WRITE:
        if (user_range(a, b)) {
            struct process *owner = output_owner(me);
            for (uint32_t i = 0; i < b; ++i) {
                if (owner)
                    collect(owner, ((const char *)a)[i]);
                else
                    console_putc(((const char *)a)[i]);
            }
            result = (int32_t)b;
        }
        break;
    case SYS_READ_LINE:
        if (user_range(a, b)) {
            wait_for_terminal(me);
            result = read_line((char *)a, b);
        }
        break;
    case SYS_GET_KEY:
        wait_for_terminal(me);
        result = keyboard_getkey();
        break;
    case SYS_SLEEP:
        task_sleep(a);
        result = 0;
        break;
    case SYS_TIME:
        result = (int32_t)timer_milliseconds();
        break;
    case SYS_GETPID:
        result = (int32_t)self->id;
        break;
    case SYS_SBRK:
        result = grow_heap(self, (int32_t)a);
        break;
    case SYS_READ_FILE: {
        const char *path = user_path(a);
        struct fs_node *file = path ? fs_lookup(folder(me), path) : 0;
        if (file && !file->is_dir && user_range(b, c)) {
            memcpy((void *)b, file->data, file->size < c ? file->size : c);
            result = (int32_t)file->size;
        }
        break;
    }
    case SYS_WRITE_FILE:
    case SYS_APPEND_FILE:
        result = save_file(me, a, b, c, frame->eax == SYS_APPEND_FILE);
        break;
    case SYS_SPAWN:
        result = spawn(me, a, b);
        break;
    case SYS_WAIT:
        result = wait_child(me, a);
        break;
    }
    frame->eax = (uint32_t)result;
    return frame;
}

/* ---- faults ------------------------------------------------------------ */

struct interrupt_frame *process_fault(struct interrupt_frame *frame, const char *what)
{
    struct task *self = task_current();
    uint32_t address = 0;
    if (frame->vector == 14)
        __asm__ volatile("mov %%cr2, %0" : "=r"(address));
    int in_program = (frame->cs & 3) == 3;
    if (!self->page_directory ||
        (!in_program && !(frame->vector == 14 && user_range(address, 1))))
        return 0; /* a kernel bug: let the caller panic */

    console_set_color(0x0C);
    if (!in_program)
        kprintf("\n[%s] passed a bad address (%p) to the kernel.", self->name, (void *)address);
    else if (frame->vector == 14)
        kprintf("\n[%s] %s: %s %p (%s) at eip %p.", self->name, what,
                frame->error_code & 2 ? "write to" : "read from", (void *)address,
                frame->error_code & 1 ? "not allowed" : "not mapped", (void *)frame->eip);
    else
        kprintf("\n[%s] %s at eip %p.", self->name, what, (void *)frame->eip);
    kprintf(" Program stopped; the system is fine.\n");
    console_set_color(0x07);
    task_finish(self, -(int)frame->vector - 1);
    return schedule(frame);
}

/* ---- built-in programs -------------------------------------------------- */

void process_install_programs(void)
{
    struct fs_node *root = fs_root();
    if (!fs_lookup(root, "/bin"))
        fs_create(root, "/bin", 1, 0);
    for (uint32_t i = 0; i < builtin_program_count; ++i) {
        const struct builtin_program *p = &builtin_programs[i];
        char path[FS_NAME_MAX + 8];
        ksnprintf(path, sizeof path, "/bin/%s", p->name);
        struct fs_node *file = fs_lookup(root, path);
        if (file && !file->is_dir && file->size == p->size && !memcmp(file->data, p->data, p->size))
            continue; /* already up to date: no disk write needed */
        if (!file && fs_create(root, path, 0, &file) != FS_OK)
            continue;
        if (!file->is_dir)
            fs_write(file, (const char *)p->data, p->size, 0);
    }
}
