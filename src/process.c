#include "process.h"
#include "console.h"
#include "desktop.h"
#include "fs.h"
#include "heap.h"
#include "idt.h"
#include "io.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "paging.h"
#include "pipe.h"
#include "mouse.h"
#include "net.h"
#include "ai.h"
#include "pmm.h"
#include "rtc.h"
#include "task.h"
#include "timer.h"

enum { STACK_PAGES = 8 };           /* 32 KiB of stack per program */
#define STACK_BOTTOM (USER_TOP - STACK_PAGES * PAGE_SIZE)
#define HEAP_LIMIT (STACK_BOTTOM - 0x100000u) /* a 1 MiB gap catches overflows */
enum { MAX_ARGS = 16, MAX_PROCESSES = 7 /* one less than the page directories */ };
enum { MAX_HANDLES = 32, FIRST_HANDLE = 3 /* 0, 1, 2: input, output, errors */ };
enum { OPEN_READ = 1, OPEN_WRITE = 2, OPEN_CREATE = 4, OPEN_TRUNCATE = 8, OPEN_APPEND = 16 };

enum {
    SYS_EXIT, SYS_WRITE, SYS_READ_LINE, SYS_GET_KEY, SYS_SLEEP, SYS_TIME,
    SYS_GETPID, SYS_SBRK, SYS_READ_FILE, SYS_WRITE_FILE, SYS_APPEND_FILE,
    SYS_SPAWN, SYS_WAIT, SYS_OPEN, SYS_CLOSE, SYS_READ, SYS_WRITE_TO, SYS_SEEK, SYS_STAT,
    SYS_READ_DIR, SYS_MAKE_DIR, SYS_REMOVE, SYS_RENAME, SYS_COLOR, SYS_DATE, SYS_CHANGE_DIR,
    SYS_CURRENT_DIR, SYS_MOUSE, SYS_WINDOW_OPEN, SYS_WINDOW_DRAW, SYS_WINDOW_EVENT,
    SYS_WINDOW_CLOSE, SYS_NET_INFO, SYS_RESOLVE, SYS_PING, SYS_TCP_CONNECT, SYS_TCP_SEND,
    SYS_TCP_RECEIVE, SYS_TCP_CLOSE, SYS_AI_LEARN, SYS_AI_SAY, SYS_AI_STATS, SYS_AI_FORGET,
    SYS_SCREEN,
    SYS_TERMINAL, SYS_CLIPBOARD,
};
/* SYS_SCREEN operations, in the low byte of a. */
enum { SCREEN_SIZE, SCREEN_PUT, SCREEN_CURSOR, SCREEN_CLEAR, SCREEN_RAW_KEYS };

/* An open file or folder. Folders are read one entry at a time. */
struct handle {
    struct fs_node *node; /* 0 = a free slot */
    uint32_t position;    /* byte offset, or the next entry of a folder */
    uint8_t flags;
};

/* What stat and read_dir fill in for a program. */
struct entry {
    uint32_t size, is_dir;
    char name[FS_NAME_MAX];
};

/* The programs built into the kernel image (see build.ps1). */
struct builtin_program {
    const char *name;
    const uint8_t *data;
    uint32_t size;
    const char *help; /* the first line of its source's documentation */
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
    uint32_t group;             /* the shell command line it belongs to */
    struct terminal *term;      /* the terminal it was started in */
    struct terminal *window;    /* its window on the desktop, if it opened one */
    struct pipe *in, *pipe_out;  /* | or < input, | output; 0 = the terminal */
    struct task_wait wait;
    uint8_t job;                /* shell job number, 0 if it is not a job */
    uint8_t held;               /* the shell is waiting for it in the foreground */
    uint8_t wants_input;        /* blocked until it reaches the foreground */
    uint8_t input_announced;
    uint8_t out_failed;
    uint8_t raw_keys;           /* Ctrl+C reaches it as key 3 instead of stopping it */
    char name[16];
    char cwd[FS_PATH_MAX];
    char redirect[FS_PATH_MAX]; /* absolute path for > or >>, "" for none */
    char *out;                  /* output collected for `redirect` */
    uint32_t out_length, out_capacity;
    struct handle handles[MAX_HANDLES];
};

static struct process processes[MAX_PROCESSES];
/* Each terminal has its own foreground group and jobs (struct terminal). */
static uint32_t last_group;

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
    return p->term && p->term->foreground && p->group == p->term->foreground;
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
            used |= processes[i].task && processes[i].term == console_terminal() &&
                    processes[i].job == n;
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
    p->term = console_terminal();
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

/* ---- groups: one command line, e.g. a | b | c --------------------------- */

/* A program the shell started for group g (its children have a parent). */
static int member(const struct process *p, uint32_t g)
{
    return p->task && !p->parent && p->group == g;
}

static int group_running(uint32_t g)
{
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (member(&processes[i], g) && !processes[i].wait.done)
            return 1;
    return 0;
}

/* The last program in the line: its exit code is the group's. */
static struct process *group_last(uint32_t g)
{
    struct process *last = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (member(&processes[i], g) && (!last || processes[i].pid > last->pid))
            last = &processes[i];
    return last;
}

/* The members in the order they were started: "primes | grep | wc". */
static void print_group(uint32_t g)
{
    uint32_t after = 0;
    for (;;) {
        struct process *next = 0;
        for (int i = 0; i < MAX_PROCESSES; ++i) {
            struct process *p = &processes[i];
            if (member(p, g) && p->pid > after && (!next || p->pid < next->pid))
                next = p;
        }
        if (!next)
            return;
        kprintf("%s%s", after ? " | " : "", next->name);
        after = next->pid;
    }
}

static void release_group(uint32_t g)
{
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (member(&processes[i], g)) {
            save_output(&processes[i]);
            release(&processes[i]);
        }
}

/* Ends every program of the group, and what they started. */
static int kill_group(uint32_t g, int code)
{
    int any = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (running(&processes[i]) && processes[i].group == g && !parent_of(&processes[i])) {
            kill_tree(&processes[i], code);
            any = 1;
        }
    return any;
}

uint32_t process_group_new(void)
{
    return ++last_group;
}

uint32_t process_next_group(void)
{
    return last_group + 1;
}

uint32_t process_capture_from(uint32_t group)
{
    struct terminal *t = console_terminal();
    uint32_t old = t->capture_from;
    t->capture_from = group;
    return old;
}

int process_add(uint32_t g, struct fs_node *cwd, int argc, char **argv, struct pipe *in,
                struct pipe *out, const char *redirect, int append)
{
    console_terminal()->shell_task = task_current();
    struct fs_node *file = process_find(cwd, argv[0]);
    if (!file || file->is_dir)
        return PROCESS_NOT_FOUND;
    char output[FS_PATH_MAX];
    output[0] = 0;
    if (redirect && !open_output(cwd, redirect, append, output))
        return PROCESS_BAD_OUTPUT;
    char where[FS_PATH_MAX];
    fs_path(cwd, where, sizeof where);

    int error;
    struct process *p = start(where, file, argc, argv, 0, task_current(), &error);
    if (!p)
        return error;
    strlcopy(p->redirect, output, sizeof p->redirect);
    p->group = g;
    p->in = in;
    p->pipe_out = out;
    if (in)
        pipe_open(in, 0);
    if (out)
        pipe_open(out, 1);
    return 0;
}

void process_group_cancel(uint32_t g)
{
    kill_group(g, -9);
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (member(&processes[i], g))
            release(&processes[i]);
}

int process_group_start(uint32_t g, int background)
{
    uint32_t flags = irq_save();
    uint8_t number = background ? new_job_number() : 0;
    if (!background)
        console_terminal()->foreground = g;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (member(p, g)) {
            p->job = number;
            p->held = !background;
            task_unblock(p->task);
        }
    }
    irq_restore(flags);
    if (background) {
        kprintf("[%u] ", number);
        print_group(g);
        kprintf(" started (process");
        for (int i = 0; i < MAX_PROCESSES; ++i)
            if (member(&processes[i], g))
                kprintf(" %u", processes[i].pid);
        kprintf(")\n");
    }
    return number;
}

/* Gives group g the keyboard and waits for it; returns the last exit code. */
int process_group_wait(uint32_t g)
{
    struct terminal *t = console_terminal();
    uint32_t flags = irq_save();
    t->foreground = g;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (member(p, g)) {
            p->held = 1;
            p->job = 0;
        }
        if (running(p) && p->wants_input && in_foreground(p))
            task_unblock(p->task);
    }
    while (group_running(g))
        task_block();
    t->foreground = 0;
    irq_restore(flags);
    struct process *last = group_last(g);
    int code = last ? last->wait.code : 0;
    release_group(g);
    return code;
}

int process_group_interrupted(uint32_t g)
{
    return console_terminal()->interrupted == g;
}

int process_interrupt(struct terminal *t)
{
    if (!t || !t->foreground)
        return 0;
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (running(&processes[i]) && processes[i].group == t->foreground && processes[i].raw_keys)
            return 0; /* a full-screen program such as vi handles Ctrl+C itself */
    if (!kill_group(t->foreground, 130))
        return 0;
    t->interrupted = t->foreground;
    console_write_to(t, "^C\n");
    return 1;
}

void process_terminal_closed(struct terminal *t)
{
    uint32_t flags = irq_save();
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->task && p->term == t) {
            if (!p->wait.done)
                task_finish(p->task, -9);
            release(p);
        }
    }
    irq_restore(flags);
}

/* The group of job `number`, or of the newest job for 0. */
static uint32_t job_group(uint32_t number)
{
    struct process *found = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->task && p->job && p->term == console_terminal() &&
            (number ? p->job == number : !found || p->job > found->job))
            found = p;
    }
    return found ? found->group : 0;
}

static uint8_t group_job(uint32_t g)
{
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (member(&processes[i], g) && processes[i].job)
            return processes[i].job;
    return 0;
}

int process_has_news(void)
{
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        struct process *p = &processes[i];
        if (p->task && p->term == console_terminal() &&
            ((p->job && !group_running(p->group)) || (p->parent && !parent_of(p)) ||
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
        if (!p->task || !p->parent || parent_of(p) || p->term != console_terminal())
            continue;
        uint32_t flags = irq_save();
        p->parent = 0;
        int alive = !p->wait.done;
        if (alive) {
            p->task->waiter = p->term->shell_task;
            p->group = process_group_new();
        }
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
        if (!p->task || p->term != console_terminal())
            continue;
        if (p->job && !group_running(p->group)) {
            kprintf("[%u] %s  ", p->job, ending(group_last(p->group)->wait.code));
            print_group(p->group);
            kprintf("\n");
            release_group(p->group);
        } else if (running(p) && p->wants_input && !p->input_announced) {
            p->input_announced = 1;
            uint32_t number = group_job(p->group);
            kprintf("[%u] %s is waiting for input: type fg %u\n", number, p->name, number);
        }
    }
}

void process_list_jobs(void)
{
    int any = 0;
    for (int i = 0; i < MAX_PROCESSES; ++i) {
        const struct process *p = &processes[i];
        uint32_t g = p->group;
        if (!p->task || !p->job || p != group_last(g) || p->term != console_terminal())
            continue; /* one line per job of this terminal */
        any = 1;
        const char *state = group_running(g) ? "Running" : ending(p->wait.code);
        for (int j = 0; j < MAX_PROCESSES; ++j)
            if (running(&processes[j]) && processes[j].group == g && processes[j].wants_input)
                state = "Waiting for input";
        kprintf("[%u] %s  ", p->job, state);
        print_group(g);
        kprintf("\n");
    }
    if (!any)
        kprintf("No background programs. Start one with: program &\n");
}

int process_foreground_job(uint32_t number)
{
    uint32_t g = job_group(number);
    if (!g)
        return -1;
    print_group(g);
    kprintf("\n");
    for (int i = 0; i < MAX_PROCESSES; ++i)
        if (processes[i].group == g)
            processes[i].input_announced = 0;
    return process_group_wait(g);
}

int process_kill_job(uint32_t number)
{
    uint32_t flags = irq_save();
    uint32_t g = job_group(number);
    int any = g && kill_group(g, -9);
    irq_restore(flags);
    return any;
}

/* A program ended (any way at all): let go of its pipes, so the program
   reading from it sees the end and the one writing to it stops. */
void process_task_ended(struct task *t)
{
    struct process *p = by_pid(t->id);
    if (!p || p->task != t)
        return;
    for (int i = 0; i < MAX_HANDLES; ++i)
        if (p->handles[i].node) {
            --p->handles[i].node->opens;
            p->handles[i].node = 0;
        }
    struct pipe *in = p->in, *out = p->pipe_out;
    pipe_forget(in, t);
    pipe_forget(out, t);
    p->in = p->pipe_out = 0;
    pipe_close(in, 0);
    pipe_close(out, 1);
    if (p->window) {
        desktop_window_closed(p->window);
        p->window = 0;
    }
    tcp_program_ended(p->pid);
}

/* ---- system calls ------------------------------------------------------ */

/* A background program that wants the keyboard waits for fg. */
static void wait_for_terminal(struct process *me)
{
    while (!in_foreground(me)) {
        me->wants_input = 1;
        if (me->term->shell_task)
            task_unblock(me->term->shell_task);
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
        if (key == 4 && !length) { /* Ctrl+D on an empty line: end of input */
            console_putc('\n');
            return -1;
        }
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

/* A line from a pipe, without its newline; -1 at the end. */
static int32_t pipe_line(struct pipe *pipe, char *buffer, uint32_t capacity)
{
    uint32_t length = 0;
    char c;
    while (length < capacity) {
        if (pipe_read(pipe, &c, 1) <= 0)
            return length ? (int32_t)length : -1;
        if (c == '\n')
            break;
        buffer[length++] = c == '\t' || (c >= ' ' && c < 127) ? c : '?';
    }
    return (int32_t)length;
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

/* Starts the program a command line names (words split at spaces only),
   blocked; 0 and *error if it can't. */
static struct process *start_line(const char *cwd, char *line, uint32_t parent, struct task *waiter, int *error)
{
    char *argv[MAX_ARGS];
    int argc = 0;
    for (char *c = line; *c && argc < MAX_ARGS;) {
        while (*c == ' ')
            *c++ = 0;
        if (!*c)
            break;
        argv[argc++] = c;
        while (*c && *c != ' ')
            ++c;
    }
    struct fs_node *dir = fs_lookup(0, cwd);
    struct fs_node *file = argc ? process_find(dir ? dir : fs_root(), argv[0]) : 0;
    *error = PROCESS_NOT_FOUND;
    return file && !file->is_dir ? start(cwd, file, argc, argv, parent, waiter, error) : 0;
}

int process_launch(const char *command, struct terminal *term)
{
    char line[256];
    int error;
    strlcopy(line, command, sizeof line);
    struct task *me = task_current();
    struct terminal *own = me->term;
    me->term = term; /* a new program prints where its starter does */
    struct process *p = start_line("/home", line, 0, 0, &error);
    me->term = own;
    if (!p)
        return error;
    p->group = process_group_new();
    task_unblock(p->task);
    return 0;
}

static int32_t spawn(struct process *me, uint32_t text, uint32_t length, int detached)
{
    char line[256];
    int error;
    if (!user_range(text, length) || length >= sizeof line)
        return -1;
    memcpy(line, (const void *)text, length);
    line[length] = 0;
    struct process *child = start_line(me->cwd, line, me->pid, task_current(), &error);
    if (!child)
        return -1;
    if (detached) { /* on its own: nobody waits for it, and its slot frees itself */
        child->parent = 0;
        child->task->waiter = 0;
        child->group = process_group_new();
        task_unblock(child->task);
        return (int32_t)child->pid;
    }
    child->group = me->group;
    child->in = me->in; /* it shares this program's pipes */
    child->pipe_out = me->pipe_out;
    if (child->in)
        pipe_open(child->in, 0);
    if (child->pipe_out)
        pipe_open(child->pipe_out, 1);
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

/* ---- file handles ------------------------------------------------------ */

static struct handle *handle(struct process *me, uint32_t number)
{
    uint32_t i = number - FIRST_HANDLE;
    return number >= FIRST_HANDLE && i < MAX_HANDLES && me->handles[i].node ? &me->handles[i] : 0;
}

/* Errors go back to programs as negative fs_result codes. */
static int32_t open_file(struct process *me, uint32_t path_address, uint32_t flags)
{
    const char *path = user_path(path_address);
    if (!path)
        return -FS_BAD_NAME;
    int slot = -1;
    for (int i = MAX_HANDLES - 1; i >= 0; --i)
        if (!me->handles[i].node)
            slot = i;
    if (slot < 0)
        return -FS_TOO_MANY;
    struct fs_node *node = fs_lookup(folder(me), path);
    int result = FS_OK;
    if (!node && (flags & OPEN_CREATE))
        result = fs_create(folder(me), path, 0, &node);
    else if (!node)
        result = FS_NOT_FOUND;
    else if (node->is_dir && (flags & OPEN_WRITE))
        result = FS_IS_DIR;
    else if ((flags & (OPEN_WRITE | OPEN_TRUNCATE)) == (OPEN_WRITE | OPEN_TRUNCATE) && node->size)
        result = fs_write(node, "", 0, 0);
    if (result != FS_OK)
        return -result;
    uint32_t irq = irq_save();
    ++node->opens;
    irq_restore(irq);
    me->handles[slot].node = node;
    me->handles[slot].position = 0;
    me->handles[slot].flags = (uint8_t)flags;
    return slot + FIRST_HANDLE;
}

static int32_t close_file(struct process *me, uint32_t number)
{
    struct handle *h = handle(me, number);
    if (!h)
        return -1;
    uint32_t irq = irq_save();
    --h->node->opens;
    h->node = 0;
    irq_restore(irq);
    return 0;
}

/* Handle 0: the program's input, as raw bytes (a typed line ends in \n). */
static int32_t read_input(struct process *me, char *buffer, uint32_t capacity)
{
    if (me->in)
        return pipe_read(me->in, buffer, capacity);
    wait_for_terminal(me);
    int32_t n = read_line(buffer, capacity - 1);
    if (n < 0)
        return 0; /* Ctrl+D */
    buffer[n] = '\n';
    return n + 1;
}

/* The next line of a file, like pipe_line. */
static int32_t file_line(struct handle *h, char *buffer, uint32_t capacity)
{
    uint32_t length = 0;
    char c;
    while (length < capacity) {
        if (!fs_read_at(h->node, h->position, &c, 1))
            return length ? (int32_t)length : -1;
        ++h->position;
        if (c == '\n')
            break;
        buffer[length++] = c == '\t' || (c >= ' ' && c < 127) ? c : '?';
    }
    return (int32_t)length;
}

static int32_t read_handle(struct process *me, uint32_t number, uint32_t buffer, uint32_t length)
{
    if (!user_range(buffer, length) || !length)
        return length ? -1 : 0;
    if (number == 0)
        return read_input(me, (char *)buffer, length);
    struct handle *h = handle(me, number);
    if (!h || !(h->flags & OPEN_READ))
        return -1;
    if (h->node->is_dir)
        return -FS_IS_DIR;
    uint32_t n = fs_read_at(h->node, h->position, (char *)buffer, length);
    h->position += n;
    return (int32_t)n;
}

/* Output for handle 1: into the pipe, the > file, or the screen. Returns
   0 if the program must stop because nobody reads its pipe any more. */
static int write_output(struct process *me, const char *data, uint32_t length)
{
    if (me->pipe_out)
        return pipe_write(me->pipe_out, data, length) >= 0;
    struct process *owner = output_owner(me);
    int captured = !owner && in_foreground(me) && me->group >= me->term->capture_from;
    for (uint32_t i = 0; i < length; ++i) {
        if (owner)
            collect(owner, data[i]);
        else if (!captured || !console_capture_putc(data[i]))
            console_putc(data[i]);
    }
    return 1;
}

static int32_t write_handle(struct process *me, uint32_t number, uint32_t data, uint32_t length)
{
    if (!length)
        return handle(me, number) || number == 2 ? 0 : -1;
    if (!user_range(data, length))
        return -1;
    if (number == 2) { /* errors always reach the screen */
        for (uint32_t i = 0; i < length; ++i)
            console_putc(((const char *)data)[i]);
        return (int32_t)length;
    }
    struct handle *h = handle(me, number);
    if (!h || !(h->flags & OPEN_WRITE))
        return -1;
    if (h->flags & OPEN_APPEND)
        h->position = h->node->size;
    /* Copy first: a bad buffer then faults before the file is touched. */
    char *copy = kmalloc(length ? length : 1);
    if (!copy)
        return -FS_NO_MEMORY;
    memcpy(copy, (const void *)data, length);
    int result = fs_write_at(h->node, h->position, copy, length);
    kfree(copy);
    if (result != FS_OK)
        return -result;
    h->position += length;
    return (int32_t)length;
}

static int32_t seek(struct process *me, uint32_t number, int32_t offset, uint32_t from)
{
    struct handle *h = handle(me, number);
    if (!h || h->node->is_dir || from > 2)
        return -1;
    int64_t base = from == 0 ? 0 : from == 1 ? h->position : h->node->size;
    int64_t target = base + offset;
    if (target < 0 || target > 0x10000000)
        return -1;
    h->position = (uint32_t)target;
    return (int32_t)target;
}

static int copy_entry(const struct fs_node *node, uint32_t out)
{
    if (!user_range(out, sizeof(struct entry)))
        return 0;
    struct entry *e = (struct entry *)out;
    e->size = node->is_dir ? 0 : node->size;
    e->is_dir = (uint32_t)node->is_dir;
    strlcopy(e->name, node->parent ? node->name : "/", sizeof e->name);
    return 1;
}

static int32_t stat(struct process *me, uint32_t path_address, uint32_t out)
{
    const char *path = user_path(path_address);
    struct fs_node *node = path ? fs_lookup(folder(me), path) : 0;
    if (!node)
        return -FS_NOT_FOUND;
    return copy_entry(node, out) ? 0 : -1;
}

/* The next entry of an open folder: 1, or 0 after the last. */
static int32_t read_dir(struct process *me, uint32_t number, uint32_t out)
{
    struct handle *h = handle(me, number);
    if (!h || !h->node->is_dir)
        return -FS_NOT_DIR;
    uint32_t irq = irq_save();
    const struct fs_node *c = h->node->children;
    for (uint32_t i = 0; c && i < h->position; ++i)
        c = c->next;
    struct entry e;
    if (c) {
        e.size = c->is_dir ? 0 : c->size;
        e.is_dir = (uint32_t)c->is_dir;
        strlcopy(e.name, c->name, sizeof e.name);
    }
    irq_restore(irq);
    if (!c)
        return 0;
    if (!user_range(out, sizeof e))
        return -1;
    memcpy((void *)out, &e, sizeof e);
    ++h->position;
    return 1;
}

static int32_t path_call(struct process *me, uint32_t call, uint32_t a, uint32_t b)
{
    const char *path = user_path(a);
    if (!path)
        return -FS_BAD_NAME;
    int result;
    if (call == SYS_MAKE_DIR) {
        result = fs_create(folder(me), path, 1, 0);
    } else if (call == SYS_REMOVE) {
        result = fs_remove(folder(me), path, (int)b);
    } else {
        char from[FS_PATH_MAX];
        strlcopy(from, path, sizeof from); /* user_path may reuse nothing, but be safe */
        const char *to = user_path(b);
        result = to ? fs_move(folder(me), from, to) : FS_BAD_NAME;
    }
    return -result;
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
    case SYS_WRITE_TO:
        if (frame->eax == SYS_WRITE) { /* write(buffer, length) = write_to(1, ...) */
            c = b;
            b = a;
            a = 1;
        }
        if (a == 1 && !c) {
            result = 0;
        } else if (a == 1 && user_range(b, c)) {
            if (!write_output(me, (const char *)b, c)) {
                task_finish(self, 141); /* nobody reads any more: stop quietly */
                return schedule(frame);
            }
            result = (int32_t)c;
        } else if (a != 1) {
            result = write_handle(me, a, b, c);
        }
        break;
    case SYS_READ_LINE:
        if (user_range(a, b) && c) { /* from an open file */
            struct handle *h = handle(me, c);
            if (h && !h->node->is_dir && (h->flags & OPEN_READ))
                result = file_line(h, (char *)a, b);
        } else if (user_range(a, b) && me->in) {
            result = pipe_line(me->in, (char *)a, b);
        } else if (user_range(a, b)) {
            wait_for_terminal(me);
            result = read_line((char *)a, b);
        }
        break;
    case SYS_GET_KEY:
        if (me->in) {
            char key;
            result = pipe_read(me->in, &key, 1) > 0 ? (uint8_t)key : -1;
        } else {
            wait_for_terminal(me);
            result = keyboard_getkey();
        }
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
            fs_read_at(file, 0, (char *)b, c);
            result = (int32_t)file->size;
        }
        break;
    }
    case SYS_WRITE_FILE:
    case SYS_APPEND_FILE:
        result = save_file(me, a, b, c, frame->eax == SYS_APPEND_FILE);
        break;
    case SYS_SPAWN:
        result = spawn(me, a, b, c != 0);
        break;
    case SYS_WAIT:
        result = wait_child(me, a);
        break;
    case SYS_OPEN:
        result = open_file(me, a, b);
        break;
    case SYS_CLOSE:
        result = close_file(me, a);
        break;
    case SYS_READ:
        result = read_handle(me, a, b, c);
        break;
    case SYS_SEEK:
        result = seek(me, a, (int32_t)b, c);
        break;
    case SYS_STAT:
        result = stat(me, a, b);
        break;
    case SYS_READ_DIR:
        result = read_dir(me, a, b);
        break;
    case SYS_MAKE_DIR:
    case SYS_REMOVE:
    case SYS_RENAME:
        result = path_call(me, frame->eax, a, b);
        break;
    case SYS_DATE: { /* year, month, day, hour, minute, second, weekday */
        struct rtc_time now;
        rtc_read(&now);
        if (user_range(a, sizeof now)) {
            memcpy((void *)a, &now, sizeof now);
            result = 0;
        }
        break;
    }
    case SYS_CHANGE_DIR: { /* the program's own folder; the shell's stays */
        const char *path = user_path(a);
        struct fs_node *dir = path ? fs_lookup(folder(me), path) : 0;
        result = !dir ? -FS_NOT_FOUND : !dir->is_dir ? -FS_NOT_DIR : 0;
        if (!result)
            fs_path(dir, me->cwd, sizeof me->cwd);
        break;
    }
    case SYS_CURRENT_DIR: /* copies the folder's path; returns its length */
        if (user_range(a, b) && b) {
            fs_path(folder(me), me->cwd, sizeof me->cwd);
            strlcopy((char *)a, me->cwd, b);
            result = (int32_t)strlen(me->cwd);
        }
        break;
    case SYS_WINDOW_OPEN: /* a window of its own; 0, or -1 if there is no desktop or room */
        if (!me->window)
            me->window = desktop_window_open(self);
        result = me->window ? 0 : -1;
        break;
    case SYS_WINDOW_DRAW: { /* draws b records from a */
        if (!me->window || b > 4096 || !user_range(a, b * sizeof(struct window_draw)))
            break;
        for (uint32_t i = 0; i < b; ++i) {
            struct window_draw d;
            char text[MAX_COLUMNS];
            memcpy(&d, (const void *)(a + i * sizeof d), sizeof d);
            if (d.op == DRAW_TEXT) {
                if (d.length > sizeof text)
                    d.length = sizeof text;
                if (!user_range((uint32_t)d.text, d.length))
                    break;
                memcpy(text, d.text, d.length);
                d.text = text;
            }
            desktop_window_draw(me->window, &d, 1);
        }
        result = 0;
        break;
    }
    case SYS_WINDOW_EVENT: { /* the next event into c, waiting up to a ms; 1, or 0 on timeout */
        struct window_event e;
        if (!me->window || !user_range(c, sizeof e))
            break;
        result = desktop_window_wait(me->window, &e, a);
        memcpy((void *)c, &e, sizeof e);
        break;
    }
    case SYS_WINDOW_CLOSE:
        if (me->window) {
            desktop_window_closed(me->window);
            me->window = 0;
        }
        result = 0;
        break;
    case SYS_NET_INFO: /* into c */
        if (user_range(c, sizeof(struct net_info))) {
            net_info((struct net_info *)c);
            result = 0;
        }
        break;
    case SYS_RESOLVE: /* name a, length b; the address into c */
        if (b <= 255 && user_range(a, b) && user_range(c, 4))
            result = net_resolve((const char *)a, b, (uint32_t *)c);
        break;
    case SYS_PING: /* address a, sequence b, timeout c ms */
        result = net_ping(a, b, c > 10000 ? 10000 : c);
        break;
    case SYS_TCP_CONNECT: /* address a, port b */
        result = b && b < 65536 ? tcp_connect(me->pid, a, b) : -1;
        break;
    case SYS_TCP_SEND: /* connection a, data b, length c */
        if (user_range(b, c))
            result = tcp_send(me->pid, a, (const void *)b, c);
        break;
    case SYS_TCP_RECEIVE: /* connection a, buffer b, capacity c */
        if (user_range(b, c))
            result = tcp_receive(me->pid, a, (void *)b, c);
        break;
    case SYS_AI_LEARN: /* text a, length b */
        if (user_range(a, b)) {
            ai_learn_text((const char *)a, b);
            result = 0;
        }
        break;
    case SYS_AI_SAY: /* buffer a holding the start, capacity b */
        if (b >= 2 && b <= 4096 && user_range(a, b))
            result = (int32_t)ai_say((char *)a, b);
        break;
    case SYS_AI_STATS: /* into c */
        if (user_range(c, sizeof(struct ai_stats))) {
            ai_stats((struct ai_stats *)c);
            result = 0;
        }
        break;
    case SYS_AI_FORGET:
        ai_forget();
        result = 0;
        break;
    case SYS_SCREEN: { /* full-screen drawing in the program's terminal */
        unsigned columns, rows, count = a >> 8;
        switch (a & 0xFF) {
        case SCREEN_SIZE:
            console_size(&columns, &rows);
            result = (int32_t)(columns << 16 | rows);
            break;
        case SCREEN_PUT: /* b = row << 16 | column, c = cells */
            if (count <= MAX_COLUMNS && user_range(c, count * 2)) {
                console_put_cells(b >> 16, b & 0xFFFF, (const uint16_t *)c, count);
                result = 0;
            }
            break;
        case SCREEN_CURSOR:
            console_place_cursor(b, c);
            result = 0;
            break;
        case SCREEN_CLEAR:
            console_clear();
            result = 0;
            break;
        case SCREEN_RAW_KEYS:
            me->raw_keys = b != 0;
            result = 0;
            break;
        }
        break;
    }
    case SYS_TCP_CLOSE:
        tcp_close(me->pid, a);
        result = 0;
        break;
    case SYS_MOUSE: { /* state; with b = 1, first waits until it changes from a */
        if (!mouse_present() || !user_range(c, sizeof(struct mouse_state)))
            break;
        struct mouse_state m;
        mouse_get(&m);
        me->term->mouse_tick = timer_ticks(); /* the desktop leaves its clicks alone */
        while (b && m.events == a) {
            me->term->mouse_tick = timer_ticks();
            task_sleep(10);
            mouse_get(&m);
        }
        memcpy((void *)c, &m, sizeof m);
        result = 0;
        break;
    }
    case SYS_TERMINAL: { /* a new desktop terminal that runs a command line */
        char line[256];
        if (b == 0 || b >= sizeof line || !user_range(a, b))
            break;
        memcpy(line, (const void *)a, b);
        line[b] = 0;
        result = desktop_request_terminal(line);
        break;
    }
    case SYS_CLIPBOARD: /* c = 1: copies it to a (b bytes at most); 0: sets it */
        if (user_range(a, b))
            result = c ? (int32_t)desktop_clipboard_get((char *)a, b) : desktop_clipboard_set((const char *)a, b) - 1;
        break;
    case SYS_COLOR: /* only when writing to the screen */
        if (!me->pipe_out && !output_owner(me) && !(console_capturing() && me->group >= me->term->capture_from))
            console_set_color((uint8_t)a);
        result = 0;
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

const char *process_program_help(const char *name)
{
    for (uint32_t i = 0; i < builtin_program_count; ++i)
        if (!strcmp(builtin_programs[i].name, name))
            return builtin_programs[i].help;
    return 0;
}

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
