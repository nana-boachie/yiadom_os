#include "commands.h"
#include "calc.h"
#include "console.h"
#include "cpu.h"
#include "fs.h"
#include "heap.h"
#include "io.h"
#include "kprintf.h"
#include "kstring.h"
#include "pmm.h"
#include "process.h"
#include "rtc.h"
#include "store.h"
#include "task.h"
#include "timer.h"
#include "vi.h"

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
    char uptime[16], text[81];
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
    kprintf("Type 'help' to see what you can do.\n\n");
}

/* ---- shell commands --------------------------------------------------- */

static void cmd_help(int argc, char **argv)
{
    if (argc > 1) {
        for (unsigned i = 0; i < shell_command_count; ++i) {
            if (!strcmp(argv[1], shell_commands[i].name)) {
                kprintf("usage: %s\n%s\n", shell_commands[i].usage, shell_commands[i].help);
                return;
            }
        }
        fail("help", argv[1], "no such command");
        return;
    }
    static const char *const groups[] = {"Files", "Time", "System", "Shell", "Programs"};
    struct fs_node *bin = fs_lookup(shell_cwd, "/bin");
    for (unsigned g = 0; g < 5; ++g) {
        uint8_t saved = console_get_color();
        console_set_color(HEADING_COLOR);
        kprintf("%-9s", groups[g]);
        console_set_color(saved);
        unsigned column = 9;
        for (unsigned i = 0; i < shell_command_count; ++i) {
            if (strcmp(shell_commands[i].group, groups[g]))
                continue;
            unsigned length = (unsigned)strlen(shell_commands[i].name) + 1;
            if (column + length > 79) {
                kprintf("\n         ");
                column = 9;
            }
            kprintf("%s ", shell_commands[i].name);
            column += length;
        }
        /* Programs in /bin, which run in ring 3 with their own memory. */
        for (struct fs_node *c = g == 4 && bin ? bin->children : 0; c; c = c->next) {
            if (!c->is_dir) {
                if (column + strlen(c->name) + 1 > 79) {
                    kprintf("\n         ");
                    column = 9;
                }
                kprintf("%s ", c->name);
                column += (unsigned)strlen(c->name) + 1;
            }
        }
        kprintf("\n");
    }
    kprintf("\n'help <command>' explains one. 'command > file' saves output, >> appends,\n"
            "< file feeds a file in, and a | b sends a's output into b.\n"
            "Keys: Up/Down history, Left/Right/Home/End edit, Tab completes, Ctrl+L clears.\n"
            "Programs run in their own protected memory; Ctrl+C stops one,\n"
            "'name &' runs one in the background (see jobs, fg, kill %%1).\n");
}

static void cmd_clear(int argc, char **argv)
{
    (void)argc; (void)argv;
    console_clear();
}

static void cmd_echo(int argc, char **argv)
{
    char text[256];
    join_args(argc, argv, 1, text, sizeof text);
    kprintf("%s\n", text);
}

static void cmd_history(int argc, char **argv)
{
    (void)argc; (void)argv;
    unsigned first = shell_history_first_number();
    for (unsigned i = 0; i < shell_history_size(); ++i)
        kprintf("%4u  %s\n", first + i, shell_history_get(i));
}

/* ---- files ------------------------------------------------------------ */

static void list_entry(const struct fs_node *node)
{
    if (node->is_dir) {
        uint8_t saved = console_get_color();
        console_set_color(DIR_COLOR);
        kprintf("  %s/\n", node->name);
        console_set_color(saved);
    } else {
        kprintf("  %-30s %8u bytes\n", node->name, node->size);
    }
}

static void list(const char *path, int heading)
{
    struct fs_node *node = fs_lookup(shell_cwd, path);
    if (!node) {
        fail("ls", path, fs_error(FS_NOT_FOUND));
        return;
    }
    if (!node->is_dir) {
        list_entry(node);
        return;
    }
    if (heading)
        kprintf("%s:\n", path);
    if (!node->children)
        kprintf("  (empty)\n");
    for (const struct fs_node *c = node->children; c; c = c->next)
        list_entry(c);
}

static void cmd_ls(int argc, char **argv)
{
    if (argc < 2) {
        list(".", 0);
        return;
    }
    for (int i = 1; i < argc; ++i)
        list(argv[i], argc > 2);
}

static void cmd_cd(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : "/home";
    struct fs_node *node = fs_lookup(shell_cwd, path);
    if (!node)
        fail("cd", path, fs_error(FS_NOT_FOUND));
    else if (!node->is_dir)
        fail("cd", path, fs_error(FS_NOT_DIR));
    else
        shell_cwd = node;
}

static void cmd_pwd(int argc, char **argv)
{
    (void)argc; (void)argv;
    char path[FS_PATH_MAX];
    fs_path(shell_cwd, path, sizeof path);
    kprintf("%s\n", path);
}

static int make_parents(const char *path)
{
    char partial[FS_PATH_MAX];
    size_t length = strlen(path);
    if (length >= sizeof partial)
        return FS_BAD_NAME;
    for (size_t i = 1; i <= length; ++i) {
        if (i != length && path[i] != '/')
            continue;
        memcpy(partial, path, i);
        partial[i] = 0;
        struct fs_node *node = fs_lookup(shell_cwd, partial);
        if (node) {
            if (!node->is_dir)
                return FS_NOT_DIR;
            continue;
        }
        int result = fs_create(shell_cwd, partial, 1, 0);
        if (result != FS_OK)
            return result;
    }
    return FS_OK;
}

static void cmd_mkdir(int argc, char **argv)
{
    int parents = argc > 1 && !strcmp(argv[1], "-p");
    int first = parents ? 2 : 1;
    if (argc <= first) {
        usage("mkdir");
        return;
    }
    for (int i = first; i < argc; ++i) {
        int result = parents ? make_parents(argv[i]) : fs_create(shell_cwd, argv[i], 1, 0);
        if (result != FS_OK)
            fail("mkdir", argv[i], fs_error(result));
    }
}

static void cmd_touch(int argc, char **argv)
{
    if (argc < 2) {
        usage("touch");
        return;
    }
    for (int i = 1; i < argc; ++i) {
        if (fs_lookup(shell_cwd, argv[i]))
            continue;
        int result = fs_create(shell_cwd, argv[i], 0, 0);
        if (result != FS_OK)
            fail("touch", argv[i], fs_error(result));
    }
}

static struct fs_node *open_file(const char *command, const char *path)
{
    struct fs_node *node = fs_lookup(shell_cwd, path);
    if (!node)
        fail(command, path, fs_error(FS_NOT_FOUND));
    else if (node->is_dir)
        fail(command, path, fs_error(FS_IS_DIR));
    else
        return node;
    return 0;
}

static void cmd_cat(int argc, char **argv)
{
    if (argc < 2 && shell_has_input) {
        write_bytes(shell_input, shell_input_length);
        return;
    }
    if (argc < 2) {
        usage("cat");
        return;
    }
    for (int i = 1; i < argc; ++i) {
        struct fs_node *file = open_file("cat", argv[i]);
        if (!file || !file->size)
            continue;
        write_bytes(file->data, file->size);
        if (file->data[file->size - 1] != '\n')
            kprintf("\n");
    }
}

static void cmd_write(int argc, char **argv)
{
    if (argc < 2) {
        usage("write");
        return;
    }
    struct fs_node *file = fs_lookup(shell_cwd, argv[1]);
    int result = FS_OK;
    if (!file)
        result = fs_create(shell_cwd, argv[1], 0, &file);
    char text[256];
    join_args(argc, argv, 2, text, sizeof text - 1);
    size_t length = strlen(text);
    text[length++] = '\n';
    if (result == FS_OK)
        result = fs_write(file, text, (uint32_t)length, 0);
    if (result != FS_OK)
        fail("write", argv[1], fs_error(result));
}

static void cmd_rm(int argc, char **argv)
{
    int recursive = argc > 1 && !strcmp(argv[1], "-r");
    int first = recursive ? 2 : 1;
    if (argc <= first) {
        usage("rm");
        return;
    }
    for (int i = first; i < argc; ++i) {
        int result = fs_remove(shell_cwd, argv[i], recursive);
        if (result == FS_NOT_EMPTY)
            fail("rm", argv[i], "folder is not empty (use rm -r)");
        else if (result != FS_OK)
            fail("rm", argv[i], fs_error(result));
    }
}

static void cmd_mv(int argc, char **argv)
{
    if (argc != 3) {
        usage("mv");
        return;
    }
    int result = fs_move(shell_cwd, argv[1], argv[2]);
    if (result != FS_OK)
        fail("mv", argv[1], fs_error(result));
}

static void cmd_cp(int argc, char **argv)
{
    if (argc != 3) {
        usage("cp");
        return;
    }
    int result = fs_copy(shell_cwd, argv[1], argv[2]);
    if (result != FS_OK)
        fail("cp", argv[1], fs_error(result));
}

static void tree(const struct fs_node *node, char *indent, unsigned depth)
{
    for (const struct fs_node *c = node->children; c; c = c->next) {
        int last = !c->next;
        kprintf("%s%s", indent, last ? "`-- " : "|-- ");
        if (c->is_dir) {
            uint8_t saved = console_get_color();
            console_set_color(DIR_COLOR);
            kprintf("%s/\n", c->name);
            console_set_color(saved);
            if (depth < 15) {
                size_t length = strlen(indent);
                strlcopy(indent + length, last ? "    " : "|   ", 5);
                tree(c, indent, depth + 1);
                indent[length] = 0;
            }
        } else {
            kprintf("%s (%u bytes)\n", c->name, c->size);
        }
    }
}

static void cmd_vi(int argc, char **argv)
{
    if (argc > 2) {
        usage("vi");
        return;
    }
    vi_edit(shell_cwd, argc > 1 ? argv[1] : 0);
}

static void cmd_tree(int argc, char **argv)
{
    const char *path = argc > 1 ? argv[1] : ".";
    struct fs_node *node = fs_lookup(shell_cwd, path);
    if (!node) {
        fail("tree", path, fs_error(FS_NOT_FOUND));
        return;
    }
    char name[FS_PATH_MAX];
    fs_path(node, name, sizeof name);
    kprintf("%s\n", name);
    if (!node->is_dir)
        return;
    char indent[80];
    indent[0] = 0;
    tree(node, indent, 0);
    uint32_t files = 0, dirs = 0, bytes = 0;
    fs_usage(node, &files, &dirs, &bytes);
    kprintf("\n%u folders, %u files, %u bytes\n", dirs - 1, files, bytes);
}

static void count_text(const char *data, uint32_t size, const char *name)
{
    uint32_t lines = 0, words = 0;
    int in_word = 0;
    for (uint32_t j = 0; j < size; ++j) {
        char c = data[j];
        if (c == '\n')
            ++lines;
        int space = c == ' ' || c == '\n' || c == '\t';
        if (!space && !in_word)
            ++words;
        in_word = !space;
    }
    kprintf("%6u lines %6u words %6u bytes%s%s\n", lines, words, size, *name ? "  " : "", name);
}

static void cmd_wc(int argc, char **argv)
{
    if (argc < 2 && shell_has_input) {
        count_text(shell_input, shell_input_length, "");
        return;
    }
    if (argc < 2) {
        usage("wc");
        return;
    }
    for (int i = 1; i < argc; ++i) {
        struct fs_node *file = open_file("wc", argv[i]);
        if (file)
            count_text(file->data, file->size, argv[i]);
    }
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
        volatile uint32_t zero = 0;
        kprintf("Dividing by zero...\n");
        volatile uint32_t result = 1 / zero;
        (void)result;
    }
}

static void save_before_power_off(void)
{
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

/* ---- table ------------------------------------------------------------ */

const struct command shell_commands[] = {
    {"ls", "Files", "ls [path...]", "List a folder's contents (default: the current folder).", cmd_ls},
    {"cd", "Files", "cd [path]", "Change the current folder (default: /home).", cmd_cd},
    {"pwd", "Files", "pwd", "Print the current folder.", cmd_pwd},
    {"mkdir", "Files", "mkdir [-p] path...", "Create folders; -p also creates missing parents.", cmd_mkdir},
    {"touch", "Files", "touch file...", "Create empty files if they do not exist.", cmd_touch},
    {"cat", "Files", "cat [file...]", "Print files, or what is piped in: ls | cat.", cmd_cat},
    {"write", "Files", "write file text...", "Replace a file's contents with one line of text.", cmd_write},
    {"rm", "Files", "rm [-r] path...", "Delete files, or folders with -r.", cmd_rm},
    {"mv", "Files", "mv from to", "Move or rename a file or folder.", cmd_mv},
    {"cp", "Files", "cp from to", "Copy a file.", cmd_cp},
    {"vi", "Files", "vi [file]", "Edit a file. i inserts, Esc returns to commands, :wq saves and quits, :q! quits without saving.", cmd_vi},
    {"tree", "Files", "tree [path]", "Show a folder and everything inside it.", cmd_tree},
    {"wc", "Files", "wc [file...]", "Count lines, words and bytes of files, or of what is piped in: primes 100 | wc.", cmd_wc},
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
    {"color", "System", "color 0xBF", "Set text color: B = background, F = foreground (0-F).", cmd_color},
    {"heaptest", "System", "heaptest", "Stress-test the kernel heap.", cmd_heaptest},
    {"crash", "System", "crash [null]", "Trigger a CPU exception to see the panic screen.", cmd_crash},
    {"sync", "System", "sync", "Save all files to disk now (this also happens automatically).", cmd_sync},
    {"df", "System", "df", "Show disk size and how much is saved.", cmd_df},
    {"reboot", "System", "reboot", "Restart the machine.", cmd_reboot},
    {"shutdown", "System", "shutdown", "Power off (QEMU).", cmd_shutdown},
    {"help", "Shell", "help [command]", "List commands or explain one.", cmd_help},
    {"clear", "Shell", "clear", "Clear the screen (also Ctrl+L).", cmd_clear},
    {"echo", "Shell", "echo text...", "Print text. Try: echo hello > note.txt", cmd_echo},
    {"history", "Shell", "history", "Show recent commands (Up/Down recall them).", cmd_history},
};
const unsigned shell_command_count = sizeof shell_commands / sizeof shell_commands[0];

static void usage(const char *name)
{
    for (unsigned i = 0; i < shell_command_count; ++i)
        if (!strcmp(shell_commands[i].name, name))
            kprintf("usage: %s\n", shell_commands[i].usage);
}
