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
    MAX_ARGS = 16,
};

enum {
    SYS_EXIT, SYS_WRITE, SYS_READ_LINE, SYS_GET_KEY, SYS_SLEEP, SYS_TIME,
    SYS_GETPID, SYS_SBRK, SYS_READ_FILE, SYS_WRITE_FILE, SYS_APPEND_FILE,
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

static struct task *foreground;
static struct fs_node *program_cwd;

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

int process_run(struct fs_node *cwd, const char *path, int argc, char **argv)
{
    struct fs_node *file = process_find(cwd, path);
    if (!file || file->is_dir)
        return PROCESS_NOT_FOUND;
    uint32_t *dir = paging_new_directory();
    if (!dir)
        return PROCESS_NO_MEMORY;

    int error;
    uint32_t brk;
    uint32_t entry = load_elf(dir, file, &brk, &error);
    if (entry && !map_range(dir, STACK_BOTTOM, USER_TOP)) {
        entry = 0;
        error = PROCESS_NO_MEMORY;
    }
    struct task *t = 0;
    if (entry) {
        t = task_create_user(file->name, dir, entry, push_arguments(dir, argc, argv));
        error = PROCESS_NO_MEMORY;
    }
    if (!t) {
        paging_free_directory(dir);
        return error;
    }

    struct task_wait wait;
    wait.done = 0;
    t->brk = brk;
    t->wait = &wait;
    t->waiter = task_current();
    program_cwd = cwd;
    foreground = t;

    uint32_t flags = irq_save();
    task_unblock(t);
    while (!wait.done)
        task_block();
    foreground = 0;
    irq_restore(flags);
    return wait.code;
}

int process_interrupt(void)
{
    if (!foreground || foreground->state == TASK_DEAD)
        return 0;
    kprintf("^C\n");
    task_finish(foreground, 130);
    return 1;
}

/* ---- system calls ------------------------------------------------------ */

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

static int32_t save_file(uint32_t path_address, uint32_t data, uint32_t length, int append)
{
    const char *path = user_path(path_address);
    if (!path || !user_range(data, length))
        return -1;
    struct fs_node *file = fs_lookup(program_cwd, path);
    if (!file && fs_create(program_cwd, path, 0, &file) != FS_OK)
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
    uint32_t a = frame->ebx, b = frame->ecx, c = frame->edx;
    int32_t result = -1;

    switch (frame->eax) {
    case SYS_EXIT:
        task_finish(self, (int)a);
        return schedule(frame);
    case SYS_WRITE:
        if (user_range(a, b)) {
            for (uint32_t i = 0; i < b; ++i)
                console_putc(((const char *)a)[i]);
            result = (int32_t)b;
        }
        break;
    case SYS_READ_LINE:
        if (user_range(a, b))
            result = read_line((char *)a, b);
        break;
    case SYS_GET_KEY:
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
        struct fs_node *file = path ? fs_lookup(program_cwd, path) : 0;
        if (file && !file->is_dir && user_range(b, c)) {
            memcpy((void *)b, file->data, file->size < c ? file->size : c);
            result = (int32_t)file->size;
        }
        break;
    }
    case SYS_WRITE_FILE:
    case SYS_APPEND_FILE:
        result = save_file(a, b, c, frame->eax == SYS_APPEND_FILE);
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

    console_capture(0, 0);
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
