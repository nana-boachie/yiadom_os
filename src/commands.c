#include "commands.h"
#include "ai.h"
#include "calc.h"
#include "console.h"
#include "cpu.h"
#include "desktop.h"
#include "fs.h"
#include "heap.h"
#include "io.h"
#include "kprintf.h"
#include "keyboard.h"
#include "kstring.h"
#include "mouse.h"
#include "pmm.h"
#include "process.h"
#include "rtc.h"
#include "store.h"
#include "task.h"
#include "timer.h"

#define OS_VERSION "0.3"

extern char kernel_start[], kernel_end[];

enum { DIR_COLOR = 0x09, ERROR_COLOR = 0x0C, HEADING_COLOR = 0x0E };

/* ---- helpers ---------------------------------------------------------- */

static void fail(const char *command, const char *what, const char *why)
{
    uint8_t saved = console_get_color();
    console_set_color(ERROR_COLOR);
    if (what)
        kprintf("%s: %s: %s\n", command, what, why);
    else
        kprintf("%s: %s\n", command, why);
    console_set_color(saved);
}

static void usage(const char *name);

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

static void join_args(int argc, char **argv, int first, char *out, uint32_t size)
{
    uint32_t at = 0;
    out[0] = 0;
    for (int i = first; i < argc; ++i) {
        for (const char *s = argv[i]; *s && at + 1 < size; ++s)
            out[at++] = *s;
        if (i + 1 < argc && at + 1 < size)
            out[at++] = ' ';
    }
    out[at] = 0;
}

static void format_uptime(char *out, unsigned size)
{
    uint32_t seconds = timer_ticks() / TIMER_HZ;
    ksnprintf(out, size, "%02u:%02u:%02u", seconds / 3600, seconds / 60 % 60,
              seconds % 60);
}

static void write_bytes(const char *data, uint32_t length)
{
    char chunk[256];
    while (length) {
        uint32_t n = length < sizeof chunk - 1 ? length : sizeof chunk - 1;
        memcpy(chunk, data, n);
        chunk[n] = 0;
        console_write(chunk);
        data += n;
        length -= n;
    }
}

/* ---- background tasks ------------------------------------------------- */

static void status_task(void)
{
    char uptime[16], text[MAX_COLUMNS + 1];
    struct rtc_time now;
    for (;;) {
        rtc_read(&now);
        format_uptime(uptime, sizeof uptime);
        ksnprintf(text, sizeof text,
                  " Yiadom OS   %02u:%02u:%02u   up %s   %u tasks   %u KiB free",
                  now.hour, now.minute, now.second, uptime, task_count(),
                  pmm_free_bytes() / 1024);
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
    for (;;) /* never yields: only the timer can take the CPU away */
        ++spin_counter;
}

void commands_start_background(void)
{
    task_create("status", status_task);
}

void commands_print_banner(void)
{
    struct fs_node *motd = fs_lookup(0, "/etc/motd");
    if (motd && !motd->is_dir) {
        write_bytes(motd->data, motd->size);
    }
    if (desktop_active())
        kprintf("Click Menu at the top left to open an app.\n");
    kprintf("Type 'help' to see what you can do.\n\n");
}

/* ---- shell commands --------------------------------------------------- */

/* By task, each with an example. Anything left out ends up in More. */
static const char *const topics[][3] = {
    {"Files", "ls cd pwd cat cp mv rm mkdir touch tree find write", "ls /home     cp notes.txt old.txt     rm old.txt"},
    {"Editing", "vi files paint", "vi notes.txt     (:help inside vi lists its keys)"},
    {"Text", "echo grep head tail sort uniq upper wc", "head -n 5 notes.txt     ls /bin | grep r"},
    {"Internet", "net ping host fetch", "ping example.com     fetch http://example.com/"},
    {"Time", "date cal clock uptime calc sleep", "calc (2+3)*7     cal"},
    {"Fun", "snake paint primes guess ai", "snake     ai say Once upon a"},
    {"System", "mem df ps kill jobs fg sync uname cpu reboot shutdown", "mem     shutdown"},
    {"Shell", "help clear history sh set exit", "help cp     echo hi > a.txt"},
    {"More", 0, 0},
};
enum { TOPICS = sizeof topics / sizeof topics[0], INDENT = 10 };

static int in_topics(const char *name)
{
    size_t n = strlen(name);
    for (unsigned g = 0; g < TOPICS; ++g)
        for (const char *at = topics[g][1]; at; at = strchr(at, ' '), at += at != 0)
            if (!strncmp(at, name, n) && (at[n] == ' ' || !at[n]))
                return 1;
    return 0;
}

static void help_name(const char *name, unsigned *column, unsigned columns)
{
    unsigned length = (unsigned)strlen(name) + 1;
    if (*column + length > columns) {
        kprintf("\n%-10s", "");
        *column = INDENT;
    }
    kprintf("%s ", name);
    *column += length;
}

static void cmd_help(int argc, char **argv)
{
    if (argc > 1) {
        for (unsigned i = 0; i < shell_command_count; ++i) {
            if (!strcmp(argv[1], shell_commands[i].name)) {
                kprintf("usage: %s\n%s\n", shell_commands[i].usage, shell_commands[i].help);
                return;
            }
        }
        const char *about = process_program_help(argv[1]);
        if (about)
            kprintf("%s\n(a program in /bin)\n", about);
        else
            fail("help", argv[1], "no such command");
        return;
    }
    unsigned columns, rows;
    console_size(&columns, &rows);
    struct fs_node *bin = fs_lookup(shell_cwd, "/bin");
    for (unsigned g = 0; g < TOPICS; ++g) {
        uint8_t saved = console_get_color();
        console_set_color(HEADING_COLOR);
        kprintf("%-10s", topics[g][0]);
        console_set_color(saved);
        unsigned column = INDENT;
        for (const char *at = topics[g][1]; at && *at;) {
            char name[FS_NAME_MAX];
            unsigned n = 0;
            while (*at && *at != ' ')
                name[n++] = *at++;
            name[n] = 0;
            at += *at == ' ';
            help_name(name, &column, columns);
        }
        if (g == TOPICS - 1) {
            for (unsigned i = 0; i < shell_command_count; ++i)
                if (!in_topics(shell_commands[i].name))
                    help_name(shell_commands[i].name, &column, columns);
            for (struct fs_node *c = bin ? bin->children : 0; c; c = c->next)
                if (!c->is_dir && !in_topics(c->name))
                    help_name(c->name, &column, columns);
        }
        kprintf("\n");
        if (topics[g][2] && rows > 30) { /* text mode has no room for them */
            console_set_color(0x08);
            kprintf("%-10s%s\n", "", topics[g][2]);
            console_set_color(saved);
        }
    }
    kprintf("\n'help cp' explains one command. Up/Down bring back what you typed,\n"
            "Tab finishes a name, Ctrl+C stops a program.\n");
    if (desktop_active())
        kprintf("Click Menu for apps; Alt+H lists the desktop's keys.\n");
}

static void cmd_clear(int argc, char **argv)
{
    (void)argc; (void)argv;
    console_clear();
}

static void cmd_history(int argc, char **argv)
{
    (void)argc; (void)argv;
    unsigned first = shell_history_first_number();
    for (unsigned i = 0; i < shell_history_size(); ++i)
        kprintf("%4u  %s\n", first + i, shell_history_get(i));
}

/* ---- files ------------------------------------------------------------ */

static void cmd_cd(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/home";
    struct fs_node *node = fs_lookup(shell_cwd, path);
    if (!node)
        fail("cd", path, fs_error(FS_NOT_FOUND));
    else if (!node->is_dir)
        fail("cd", path, fs_error(FS_NOT_DIR));
    else {
        fs_keep(shell_cwd, node);
        shell_cwd = node;
    }
}

static void cmd_pwd(int argc, char **argv)
{
    (void)argc; (void)argv;
    char path[FS_PATH_MAX];
    fs_path(shell_cwd, path, sizeof path);
    kprintf("%s\n", path);
}

/* ---- time ------------------------------------------------------------- */

static void cmd_date(int argc, char **argv)
{
    (void)argc; (void)argv;
    static const char *const months[12] = {
        "January", "February", "March", "April", "May", "June", "July",
        "August", "September", "October", "November", "December"};
    struct rtc_time t;
    rtc_read(&t);
    kprintf("%s %u %s %u, %02u:%02u:%02u (real-time clock, usually UTC)\n",
            rtc_weekday_name(t.weekday), t.day, months[t.month - 1], t.year,
            t.hour, t.minute, t.second);
}

static void cmd_uptime(int argc, char **argv)
{
    (void)argc; (void)argv;
    char text[16];
    format_uptime(text, sizeof text);
    kprintf("up %s (%u timer ticks at %u Hz)\n", text, timer_ticks(), (uint32_t)TIMER_HZ);
}

static void cmd_calc(int argc, char **argv)
{
    if (argc < 2) {
        usage("calc");
        return;
    }
    char expression[256];
    join_args(argc, argv, 1, expression, sizeof expression);
    int32_t result;
    const char *error;
    if (calc_evaluate(expression, &result, &error))
        fail("calc", 0, error);
    else
        kprintf("= %d  (0x%X)\n", result, (uint32_t)result);
}

static void cmd_sleep(int argc, char **argv)
{
    uint32_t ms;
    if (argc < 2 || !parse_number(argv[1], &ms)) {
        usage("sleep");
        return;
    }
    task_sleep(ms);
}

/* ---- system ----------------------------------------------------------- */

static void cmd_uname(int argc, char **argv)
{
    (void)argc; (void)argv;
    kprintf("Yiadom OS %s i686 (built %s %s)\n", OS_VERSION, __DATE__, __TIME__);
}

static void cmd_cpu(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct cpu_info info;
    cpu_identify(&info);
    if (!info.has_cpuid) {
        kprintf("This CPU does not support CPUID.\n");
        return;
    }
    char features[256];
    cpu_feature_list(&info, features, sizeof features);
    kprintf("Vendor    %s\n", info.vendor);
    if (info.brand[0])
        kprintf("Model     %s\n", info.brand);
    kprintf("Family    %u, model %u, stepping %u\n", info.family, info.model, info.stepping);
    kprintf("Features  %s\n", features);
}

static void cmd_mem(int argc, char **argv)
{
    (void)argc; (void)argv;
    struct heap_stats h;
    heap_get_stats(&h);
    uint32_t total = pmm_total_bytes(), free = pmm_free_bytes();
    uint32_t files = 0, dirs = 0, bytes = 0;
    fs_usage(fs_root(), &files, &dirs, &bytes);
    kprintf("Physical  %u KiB total, %u KiB used, %u KiB free\n", total / 1024,
            (total - free) / 1024, free / 1024);
    kprintf("Kernel    %p-%p, %u KiB\n", (void *)kernel_start, (void *)kernel_end,
            (uint32_t)(kernel_end - kernel_start) / 1024);
    kprintf("Heap      %u KiB mapped, %u bytes in use, %u bytes free, %u blocks\n",
            h.mapped_bytes / 1024, h.used_bytes, h.free_bytes, h.blocks);
    kprintf("Files     %u files in %u folders, %u bytes\n", files, dirs, bytes);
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

static void cmd_spawn(int argc, char **argv)
{
    int spinner = argc > 1 && !strcmp(argv[1], "spinner");
    const char *name = spinner ? "spinner" : "counter";
    struct task *t = task_create(name, spinner ? spinner_task : counter_task);
    if (t)
        kprintf("Started task %u (%s)\n", t->id, name);
    else
        fail("spawn", 0, "out of memory");
}

static void cmd_kill(int argc, char **argv)
{
    uint32_t id;
    if (argc >= 2 && argv[1][0] == '%') {
        if (!parse_number(argv[1] + 1, &id))
            usage("kill");
        else if (!process_kill_job(id))
            fail("kill", argv[1], "no such running job (see 'jobs')");
        return;
    }
    if (argc < 2 || !parse_number(argv[1], &id)) {
        usage("kill");
        return;
    }
    if (task_kill(id))
        kprintf("Killed task %u\n", id);
    else
        fail("kill", argv[1], "no such task, or it cannot be killed");
}

static void cmd_jobs(int argc, char **argv)
{
    (void)argc; (void)argv;
    process_list_jobs();
}

static void cmd_fg(int argc, char **argv)
{
    uint32_t number = 0;
    if (argc > 1 && !parse_number(argv[1][0] == '%' ? argv[1] + 1 : argv[1], &number)) {
        usage("fg");
        return;
    }
    if (process_foreground_job(number) == -1)
        fail("fg", argc > 1 ? argv[1] : 0, "no such job (see 'jobs')");
}

/* A mouse tester: the pointer is a highlighted cell; the left button
   paints, the right one erases, any key leaves. */
static int mouse_moved(void)
{
    static uint32_t seen;
    struct mouse_state m;
    mouse_get(&m);
    if (m.events == seen)
        return 0;
    seen = m.events;
    return 1;
}

static void cmd_mouse(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!mouse_present()) {
        kprintf("No PS/2 mouse found.\n");
        return;
    }
    unsigned columns, rows;
    console_size(&columns, &rows);
    --rows; /* the last row explains the keys */
    char *canvas = kmalloc(columns * rows);
    if (!canvas)
        return;
    memset(canvas, ' ', columns * rows);
    console_clear();
    unsigned old_row = 0, old_column = 0;
    int shown = 0;
    for (;;) {
        struct mouse_state m;
        mouse_get(&m);
        unsigned row, column;
        int inside = console_cell_at(m.x, m.y, &row, &column) && row < rows;
        if (inside && (m.buttons & MOUSE_LEFT))
            canvas[row * columns + column] = '#';
        if (inside && (m.buttons & MOUSE_RIGHT))
            canvas[row * columns + column] = ' ';
        char cell[2] = {0, 0};
        if (shown) {
            cell[0] = canvas[old_row * columns + old_column];
            console_put(old_row, old_column, cell, 0x0E);
        }
        if (inside) {
            cell[0] = canvas[row * columns + column];
            console_put(row, column, cell, 0x70);
            old_row = row;
            old_column = column;
        }
        shown = inside;
        char info[MAX_COLUMNS + 1];
        ksnprintf(info, sizeof info, " Mouse  x %3d  y %3d  %s %s %s  | left paints, right erases, a key quits ",
                  m.x, m.y, m.buttons & MOUSE_LEFT ? "L" : "-", m.buttons & MOUSE_MIDDLE ? "M" : "-",
                  m.buttons & MOUSE_RIGHT ? "R" : "-");
        console_put(rows, 0, info, 0x1F);
        console_place_cursor(rows, columns - 1);
        if (keyboard_getkey_or(mouse_moved) >= 0 || console_closing())
            break;
    }
    kfree(canvas);
    console_clear();
}

static void cmd_color(int argc, char **argv)
{
    uint32_t value;
    if (argc < 2 || !parse_number(argv[1], &value) || value > 0xFF) {
        usage("color");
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
                fail("heaptest", 0, "allocation failed");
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
        /* In C, 1 / 0 is undefined, so the compiler may turn it into a
           comparison; the div instruction itself is what traps. */
        uint32_t zero = 0, result;
        kprintf("Dividing by zero...\n");
        __asm__ volatile("xor %%edx, %%edx; divl %1" : "=a"(result) : "r"(zero), "0"(1u) : "edx");
        (void)result;
    }
}

static void save_before_power_off(void)
{
    ai_save(1);
    if (store_available() && !store_sync())
        fail("disk", 0, "could not save files before stopping");
}

static void cmd_sync(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (!store_available()) {
        fail("sync", 0, "no disk attached; files are kept in memory only");
        return;
    }
    ai_save(1);
    if (store_sync())
        kprintf("All files saved to disk.\n");
    else
        fail("sync", 0, "write failed");
}

static void cmd_df(int argc, char **argv)
{
    (void)argc; (void)argv;
    uint32_t files = 0, dirs = 0, bytes = 0;
    fs_usage(fs_root(), &files, &dirs, &bytes);
    if (!store_available()) {
        kprintf("No disk attached. In memory: %u files, %u bytes.\n", files, bytes);
        return;
    }
    struct store_info info;
    store_get_info(&info);
    uint32_t used_percent = info.slot_bytes ? info.saved_bytes * 100 / info.slot_bytes : 0;
    kprintf("Disk      %u KiB, room for %u KiB of files (two copies kept)\n",
            info.disk_bytes / 1024, info.slot_bytes / 1024);
    --dirs; /* don't count / itself */
    kprintf("Saved     %u bytes (%u%% full), save #%u, %u s ago\n", info.saved_bytes,
            used_percent, info.generation, info.saved_ms_ago / 1000);
    kprintf("Files     %u files in %u folders, %u bytes of content\n", files, dirs, bytes);
    kprintf("Status    %s\n", info.pending ? "changes waiting to be saved" : "everything saved");
}

static void cmd_reboot(int argc, char **argv)
{
    (void)argc; (void)argv;
    save_before_power_off();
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
    save_before_power_off();
    kprintf("Shutting down...\n");
    __asm__ volatile("cli");
    outw(0x604, 0x2000);  /* QEMU ACPI power off */
    outw(0xB004, 0x2000); /* older QEMU and Bochs */
    kprintf("It is now safe to turn off your computer.\n");
    for (;;)
        __asm__ volatile("hlt");
}

void commands_power_off(int restart)
{
    if (restart)
        cmd_reboot(0, 0);
    else
        cmd_shutdown(0, 0);
}

/* ---- table ------------------------------------------------------------ */

const struct command shell_commands[] = {
    {"cd", "Files", "cd [path]", "Change the current folder (default: /home).", cmd_cd},
    {"pwd", "Files", "pwd", "Print the current folder.", cmd_pwd},
    {"date", "Time", "date", "Show the date and time from the real-time clock.", cmd_date},
    {"uptime", "Time", "uptime", "Time since boot.", cmd_uptime},
    {"calc", "Time", "calc expression", "Integer arithmetic: + - * / % ( ), hex like 0xFF.", cmd_calc},
    {"sleep", "Time", "sleep milliseconds", "Pause the shell.", cmd_sleep},
    {"uname", "System", "uname", "Show the OS version.", cmd_uname},
    {"cpu", "System", "cpu", "Show the processor model and features.", cmd_cpu},
    {"mem", "System", "mem", "Show memory, heap and file usage.", cmd_mem},
    {"ps", "System", "ps", "List running tasks.", cmd_ps},
    {"spawn", "System", "spawn [counter|spinner]", "Start a demo task: counter finishes after 5 s, spinner runs until killed.", cmd_spawn},
    {"kill", "System", "kill id | kill %job", "Stop a task, or a background job by its number.", cmd_kill},
    {"jobs", "Programs", "jobs", "List programs running in the background (start one with: name &).", cmd_jobs},
    {"fg", "Programs", "fg [job]", "Bring a background program (the newest if no number) to the front, e.g. so it can read the keyboard.", cmd_fg},
    {"mouse", "System", "mouse", "Try the mouse: a highlighted cell follows it; left button paints, right erases.", cmd_mouse},
    {"color", "System", "color 0xBF", "Set text color: B = background, F = foreground (0-F).", cmd_color},
    {"heaptest", "System", "heaptest", "Stress-test the kernel heap.", cmd_heaptest},
    {"crash", "System", "crash [null]", "Trigger a CPU exception to see the panic screen.", cmd_crash},
    {"sync", "System", "sync", "Save all files to disk now (this also happens automatically).", cmd_sync},
    {"df", "System", "df", "Show disk size and how much is saved.", cmd_df},
    {"reboot", "System", "reboot", "Restart the machine.", cmd_reboot},
    {"shutdown", "System", "shutdown", "Power off (QEMU).", cmd_shutdown},
    {"help", "Shell", "help [command]", "List commands or explain one.", cmd_help},
    {"clear", "Shell", "clear", "Clear the screen (also Ctrl+L).", cmd_clear},
    {"history", "Shell", "history", "Show recent commands (Up/Down recall them).", cmd_history},
    {"sh", "Shell", "sh file [args...]", "Run a script: each line as if typed. # comments, $1..$9 arguments, $? the last status, exit [n] leaves it. /etc/startup runs at boot.", shell_cmd_sh},
    {"set", "Shell", "set [name [value...]]", "Set a variable, used as $name; 'set name' removes it, 'set' lists them.", shell_cmd_set},
    {"exit", "Shell", "exit [status]", "Leave the running script.", shell_cmd_exit},
};
const unsigned shell_command_count = sizeof shell_commands / sizeof shell_commands[0];

static void usage(const char *name)
{
    for (unsigned i = 0; i < shell_command_count; ++i)
        if (!strcmp(shell_commands[i].name, name))
            kprintf("usage: %s\n", shell_commands[i].usage);
}
