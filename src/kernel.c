#include <stdint.h>
#include "console.h"

__attribute__((noreturn)) void kernel_main(uint32_t boot_magic)
{
    console_clear();
    if (boot_magic == 0x2BADB002) {
        console_set_color(0x0A);
        console_write("Yiadom OS - written in C\n\n");
        console_set_color(0x07);
        console_write("Lesson 2: a text console\n");
        console_write("Newlines move the cursor. Long lines wrap automatically.\n\n");
        for (unsigned int line = 0; line < 30; ++line)
            console_write("Hello from the C kernel!\n");
        console_set_color(0x0B);
        console_write("Try changing the loop count from 5 to 30 to see scrolling.\n");
    } else {
        console_set_color(0x0C);
        console_write("Boot error: expected a Multiboot loader.\n");
    }
    for (;;) __asm__ volatile ("hlt");
}
