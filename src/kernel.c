#include <stdint.h>
#include "console.h"
#include "fs.h"
#include "gdt.h"
#include "idt.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "multiboot.h"
#include "mouse.h"
#include "net.h"
#include "ai.h"
#include "desktop.h"
#include "commands.h"
#include "paging.h"
#include "pic.h"
#include "pmm.h"
#include "serial.h"
#include "process.h"
#include "shell.h"
#include "store.h"
#include "task.h"
#include "timer.h"

/* True if the boot command line has `word` as a separate word. GRUB passes
   the kernel's path first, then the options: "/boot/yiadom.elf fresh". */
static int boot_option(const char *line, const char *word)
{
    size_t n = strlen(word);
    for (const char *c = line; *c; ++c)
        if ((c == line || c[-1] == ' ') && !strncmp(c, word, n) && (c[n] == ' ' || !c[n]))
            return 1;
    return 0;
}

static void ok(const char *what)
{
    console_set_color(0x0A);
    kprintf("  [ ok ] ");
    console_set_color(0x07);
    kprintf("%s\n", what);
}

static void ok_mac(const uint8_t *mac)
{
    ok("Intel e1000 network card; asking DHCP for an address ('net' shows it)");
    kprintf("         hardware address %02x:%02x:%02x:%02x:%02x:%02x\n", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
}

__attribute__((noreturn)) void kernel_main(uint32_t boot_magic,
                                           const struct multiboot_info *info)
{
    serial_init();
    console_clear();
    console_status(" Yiadom OS   booting...");

    if (boot_magic != MULTIBOOT_BOOT_MAGIC) {
        console_set_color(0x0C);
        kprintf("Boot error: expected a Multiboot loader.\n");
        for (;;) __asm__ volatile ("cli; hlt");
    }

    /* Copy the loader's name now; low memory is not ours to trust later. */
    char loader[32];
    loader[0] = 0;
    if (info->flags & MULTIBOOT_INFO_LOADER_NAME)
        strlcopy(loader, (const char *)info->boot_loader_name, sizeof loader);
    char options[64];
    options[0] = 0;
    if (info->flags & MULTIBOOT_INFO_CMDLINE)
        strlcopy(options, (const char *)info->cmdline, sizeof options);

    console_set_color(0x0B);
    kprintf("  __   ___           _                    ___  ____\n"
            "  \\ \\ / (_) __ _  __| | ___  _ __ ___    / _ \\/ ___|\n"
            "   \\ V /| |/ _` |/ _` |/ _ \\| '_ ` _ \\  | | | \\___ \\\n"
            "    | | | | (_| | (_| | (_) | | | | | | | |_| |___) |\n"
            "    |_| |_|\\__,_|\\__,_|\\___/|_| |_| |_|  \\___/|____/\n\n");
    console_set_color(0x07);

    gdt_init();
    ok("Segment table (GDT)");
    idt_init();
    pic_init();
    ok("Interrupt table (IDT) and interrupt controllers");

    pmm_init(info);
    kprintf("  [ ok ] Physical memory: %u KiB usable\n", pmm_total_bytes() / 1024);
    paging_init();
    ok("Paging on; page 0 unmapped to catch null pointers");

    fs_init();
    switch (boot_option(options, "fresh") ? STORE_SKIPPED : store_init()) {
    case STORE_SKIPPED:
        ok("Fresh start: saved files left on disk, not loaded or changed");
        break;
    case STORE_LOADED:
        ok("Files loaded from disk");
        break;
    case STORE_FORMATTED:
        ok("New disk formatted; files will be saved to it");
        break;
    case STORE_FAILED:
        console_set_color(0x0E);
        kprintf("  [warn] ");
        console_set_color(0x07);
        kprintf("Disk found but could not be written; files stay in memory\n");
        break;
    case STORE_NO_DISK:
        console_set_color(0x0E);
        kprintf("  [warn] ");
        console_set_color(0x07);
        kprintf("No disk attached; files stay in memory and vanish on reboot\n");
        break;
    }
    process_install_programs();
    tasks_init();
    store_start_autosave();
    ok("Scheduler, idle task and autosave");
    timer_init();
    keyboard_init();
    int mouse = mouse_init(); /* before interrupts: it talks to the controller */
    __asm__ volatile ("sti");
    ok("Timer (100 Hz) and keyboard interrupts");
    if (mouse) {
        mouse_on_event(keyboard_wake);
        ok("PS/2 mouse");
    }

    uint8_t mac[6];
    if (net_start(mac))
        ok_mac(mac);
    ai_load();
    struct ai_stats s;
    ai_stats(&s);
    if (s.commands || s.text_chars)
        kprintf("  [ ok ] Tiny AI: has learned %u commands and %u characters of text\n", s.commands, s.text_chars);
    else
        ok("Tiny AI: ready to learn (type 'ai' to see what it knows)");
    if (loader[0])
        kprintf("  Booted by %s.\n", loader);
    commands_start_background();
    if (!boot_option(options, "text") && desktop_start())
        desktop_run(); /* the boot task draws the desktop from now on */
    kprintf("\n");
    shell_run(1);
    for (;;)
        __asm__ volatile ("hlt");
}
