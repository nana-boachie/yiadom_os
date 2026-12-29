/* crashme [how]: crashes on purpose. The kernel stops just this program
   and keeps running, which shows the memory protection at work. */
#include "sys.h"

/* Writing the buffer before the call and reading it after keeps the compiler
   from turning this into a loop: every level needs its own stack frame. */
static __attribute__((noinline)) int recurse(int depth)
{
    volatile char buffer[512];
    buffer[0] = (char)depth;
    if (depth < 0)
        return 0;
    return recurse(depth + 1) + buffer[0];
}

int main(int argc, char **argv)
{
    const char *how = argc > 1 ? argv[1] : "";
    if (!strcmp(how, "null")) {
        print("Reading address 0...\n");
        flush();
        __asm__ volatile("movl 0, %%eax" : : : "eax");
    } else if (!strcmp(how, "kernel")) {
        print("Writing over the kernel at 0x00100000...\n");
        flush();
        *(volatile uint32_t *)0x00100000 = 0;
    } else if (!strcmp(how, "port")) {
        print("Talking to the keyboard controller directly...\n");
        flush();
        __asm__ volatile("outb %%al, %%dx" : : "a"(0xFE), "d"(0x64));
    } else if (!strcmp(how, "halt")) {
        print("Trying to halt the CPU...\n");
        flush();
        __asm__ volatile("cli; hlt");
    } else if (!strcmp(how, "divide")) {
        print("Dividing by zero...\n");
        flush();
        /* in assembly, because a compiler may drop a division it knows fails */
        __asm__ volatile("xorl %%edx, %%edx; xorl %%ecx, %%ecx; divl %%ecx" : : : "eax", "ecx", "edx");
    } else if (!strcmp(how, "stack")) {
        print("Recursing until the stack runs out...\n");
        flush();
        recurse(argc);
    } else if (!strcmp(how, "pointer")) {
        print("Asking the kernel to print from an unmapped address...\n");
        flush();
        syscall(1, 0x80000000u, 16, 0);
    } else {
        print("usage: crashme null|kernel|port|halt|divide|stack|pointer\n");
        return 2;
    }
    print("Still alive?! That should have been stopped.\n");
    return 1;
}
