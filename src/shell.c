#include "shell.h"
#include "console.h"
#include "heap.h"
#include "io.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "pmm.h"
#include "task.h"
#include "timer.h"

enum { LINE_MAX = 128, ARG_MAX = 8, HISTORY = 8 };

static char history[HISTORY][LINE_MAX];
static unsigned history_count;

/* ---- helpers ---------------------------------------------------------- */

static int parse_number(const char *text, uint32_t *out)
{
    uint32_t value = 0, base = 10;
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
        base = 16;
        text += 2;
    }
    if (!*text)
        return 0;
    for (; *text; ++text) {
        uint32_t digit;
        if (*text >= '0' && *text <= '9')
            digit = (uint32_t)(*text - '0');
        else if (base == 16 && *text >= 'a' && *text <= 'f')
            digit = (uint32_t)(*text - 'a' + 10);
        else if (base == 16 && *text >= 'A' && *text <= 'F')
            digit = (uint32_t)(*text - 'A' + 10);
        else
            return 0;
        value = value * base + digit;
    }
    *out = value;
    return 1;
}

static void read_line(char *line)
{
    unsigned length = 0;
    for (;;) {
        char c = keyboard_getchar();
        if (c == '\n') {
            console_putc('\n');
            line[length] = 0;
            return;
        }
        if (c == '\b') {
            if (length) {
                --length;
                console_putc('\b');
            }
        } else if (c == 12) { /* Ctrl+L */
            console_clear();
            line[0] = 0;
            return;
        } else if (c == 3) { /* Ctrl+C */
            console_write("^C\n");
            line[0] = 0;
            return;
        } else if (c >= ' ' && c < 127 && length < LINE_MAX - 1) {
            line[length++] = c;
            console_putc(c);
        }
    }
}

static void format_uptime(char *out, unsigned size)
{
    uint32_t seconds = timer_ticks() / TIMER_HZ;
    ksnprintf(out, size, "%02u:%02u:%02u", seconds / 3600, seconds / 60 % 60,
              seconds % 60);
}

/* ---- background tasks ------------------------------------------------- */

static void status_task(void)
{
    char uptime[16], text[81];
    for (;;) {
        format_uptime(uptime, sizeof uptime);
        ksnprintf(text, sizeof text,
                  " Yiadom OS   up %s   %u tasks   %u KiB free   type 'help'",
                  uptime, task_count(), pmm_free_bytes() / 1024);
        console_status(text);
        task_sleep(250);
    }
}

static void counter_task(void)
{
    uint32_t id = task_current()->id;
    for (int i = 1; i <= 5; ++i)
        task_sleep(1000);
    kprintf("\n[task %u] counter finished after 5 seconds\n", id);
}

static volatile uint32_t spin_counter;
static void spinner_task(void)
{
    /* Never sleeps or yields: only the timer can take the CPU away. */
    for (;;)
        ++spin_counter;
}

/* ---- commands --------------------------------------------------------- */

static void cmd_help(int argc, char **argv);

static void cmd_clear(int argc, char **argv)
{
    (void)argc; (void)argv;
    console_clear();
}

static void cmd_echo(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
        kprintf("%s%s", argv[i], i + 1 < argc ? " " : "");
    kprintf("\n");
}

static void cmd_uptime(int argc, char **argv)
{
    (void)argc; (void)argv;
    char text[16];
    format_uptime(text, sizeof text);
    kprintf("up %s (%u timer ticks at %u Hz)\n", text, timer_ticks(), (uint32_t)TIMER_HZ);
}

static void cmd_mem(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct heap_stats h;
    heap_get_stats(&h);
    uint32_t total = pmm_total_bytes(), free = pmm_free_bytes();
    kprintf("Physical  %u KiB total, %u KiB used, %u KiB free\n", total / 1024,
            (total - free) / 1024, free / 1024);
    kprintf("Heap      %u KiB mapped, %u bytes in use, %u bytes free, %u blocks\n",
            h.mapped_bytes / 1024, h.used_bytes, h.free_bytes, h.blocks);
}

static void print_task(const struct task *t, void *context)
{
    (void)context;
    kprintf("%4u  %-9s %8u  %s\n", t->id, task_state_name(t->state),
            t->cpu_ticks * (1000 / TIMER_HZ), t->name);
}

static void cmd_ps(int argc, char **argv)
{
    (void)argc; (void)argv;
    kprintf("  ID  STATE      CPU ms  NAME\n");
    task_for_each(print_task, 0);
}

static void start(const char *name, void (*entry)(void))
{
    struct task *t = task_create(name, entry);
    if (t)
        kprintf("Started task %u (%s)\n", t->id, name);
    else
        kprintf("Out of memory\n");
}

static void cmd_spawn(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "spinner"))
        start("spinner", spinner_task);
    else
        start("counter", counter_task);
}

static void cmd_kill(int argc, char **argv)
{
    uint32_t id;
    if (argc < 2 || !parse_number(argv[1], &id)) {
        kprintf("usage: kill <task id>\n");
        return;
    }
    kprintf(task_kill(id) ? "Killed task %u\n" : "Cannot kill task %u\n", id);
}

static void cmd_sleep(int argc, char **argv)
{
    uint32_t ms;
    if (argc < 2 || !parse_number(argv[1], &ms)) {
        kprintf("usage: sleep <milliseconds>\n");
        return;
    }
    task_sleep(ms);
}

static void cmd_color(int argc, char **argv)
{
    uint32_t value;
    if (argc < 2 || !parse_number(argv[1], &value) || value > 0xFF) {
        kprintf("usage: color <0x00-0xFF>  (high nibble background, low foreground)\n");
        return;
    }
    console_set_color((uint8_t)value);
}

static void cmd_heaptest(int argc, char **argv)
{
    (void)argc; (void)argv;
    enum { COUNT = 64 };
    void *blocks[COUNT];
    struct heap_stats before, after;
    heap_get_stats(&before);
    for (int round = 0; round < 3; ++round) {
        for (int i = 0; i < COUNT; ++i) {
            uint32_t size = (uint32_t)(16 + (i * 37 + round * 101) % 2000);
            blocks[i] = kmalloc(size);
            if (!blocks[i]) {
                kprintf("heaptest: allocation %d failed\n", i);
                return;
            }
            memset(blocks[i], i, size);
        }
        for (int i = 0; i < COUNT; i += 2)
            kfree(blocks[i]);
        for (int i = 1; i < COUNT; i += 2)
            kfree(blocks[i]);
    }
    heap_get_stats(&after);
    kprintf("heaptest: 192 allocations and frees OK; %u bytes in use before, %u after\n",
            before.used_bytes, after.used_bytes);
}

static void cmd_crash(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "null")) {
        volatile uint32_t *null_pointer = 0;
        kprintf("Reading address 0...\n");
        (void)*null_pointer;
    } else {
        volatile uint32_t zero = 0;
        kprintf("Dividing by zero...\n");
        volatile uint32_t result = 1 / zero;
        (void)result;
    }
}

static void cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    kprintf("Rebooting...\n");
    __asm__ volatile("cli");
    while (inb(0x64) & 2) {
    }
    outb(0x64, 0xFE); /* pulse the CPU reset line through the keyboard controller */
    for (;;)
        __asm__ volatile("hlt");
}

static void cmd_shutdown(int argc, char **argv)
{
    (void)argc; (void)argv;
    kprintf("Shutting down...\n");
    __asm__ volatile("cli");
    outw(0x604, 0x2000);  /* QEMU (i440fx/q35) ACPI power off */
    outw(0xB004, 0x2000); /* older QEMU and Bochs */
    kprintf("It is now safe to turn off your computer.\n");
    for (;;)
        __asm__ volatile("hlt");
}

static void cmd_history(int argc, char **argv)
{
    (void)argc; (void)argv;
    unsigned start = history_count > HISTORY ? history_count - HISTORY : 0;
    for (unsigned i = start; i < history_count; ++i)
        kprintf("%4u  %s\n", i + 1, history[i % HISTORY]);
}

struct command {
    const char *name;
    void (*run)(int argc, char **argv);
    const char *help;
};

static const struct command commands[] = {
    {"help", cmd_help, "list commands"},
    {"clear", cmd_clear, "clear the screen (also Ctrl+L)"},
    {"echo", cmd_echo, "print the arguments"},
    {"uptime", cmd_uptime, "time since boot"},
    {"mem", cmd_mem, "physical memory and heap usage"},
    {"ps", cmd_ps, "list tasks"},
    {"spawn", cmd_spawn, "start a task: spawn [counter|spinner]"},
    {"kill", cmd_kill, "stop a task: kill <id>"},
    {"sleep", cmd_sleep, "pause the shell: sleep <ms>"},
    {"color", cmd_color, "set text color: color 0x0A"},
    {"heaptest", cmd_heaptest, "stress-test kmalloc and kfree"},
    {"history", cmd_history, "recent commands"},
    {"crash", cmd_crash, "test the panic screen: crash [null]"},
    {"reboot", cmd_reboot, "restart the machine"},
    {"shutdown", cmd_shutdown, "power off (QEMU)"},
};
enum { COMMAND_COUNT = sizeof commands / sizeof commands[0] };

static void cmd_help(int argc, char **argv)
{
    (void)argc; (void)argv;
    for (unsigned i = 0; i < COMMAND_COUNT; ++i)
        kprintf("  %-10s %s\n", commands[i].name, commands[i].help);
}

static void run_line(char *line)
{
    char *argv[ARG_MAX];
    int argc = 0;
    for (char *p = line; *p && argc < ARG_MAX;) {
        while (*p == ' ')
            *p++ = 0;
        if (!*p)
            break;
        argv[argc++] = p;
        while (*p && *p != ' ')
            ++p;
    }
    if (!argc)
        return;
    for (unsigned i = 0; i < COMMAND_COUNT; ++i) {
        if (!strcmp(argv[0], commands[i].name)) {
            commands[i].run(argc, argv);
            return;
        }
    }
    kprintf("%s: command not found (type 'help')\n", argv[0]);
}

void shell_run(void)
{
    task_create("status", status_task);
    char line[LINE_MAX];
    for (;;) {
        uint8_t saved = console_get_color();
        console_set_color(0x0A);
        console_write("yiadom> ");
        console_set_color(saved);
        read_line(line);
        if (line[0]) {
            strlcopy(history[history_count++ % HISTORY], line, LINE_MAX);
            run_line(line);
        }
    }
}
