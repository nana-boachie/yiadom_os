#include <stdint.h>
#include "console.h"
#include "fs.h"
#include "gdt.h"
#include "idt.h"
#include "keyboard.h"
#include "kprintf.h"
#include "kstring.h"
#include "multiboot.h"
#include "paging.h"
#include "pic.h"
#include "pmm.h"
#include "serial.h"
#include "process.h"
#include "shell.h"
#include "store.h"
#include "task.h"
#include "timer.h"

static void ok(const char *what)
{
    console_set_color(0x0A);
    kprintf("  [ ok ] ");
    console_set_color(0x07);
    kprintf("%s\n", what);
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
    switch (store_init()) {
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
    __asm__ volatile ("sti");
    ok("Timer (100 Hz) and keyboard interrupts");

    if (loader[0])
        kprintf("  Booted by %s.\n", loader);
    kprintf("\n");
    shell_run();
}
