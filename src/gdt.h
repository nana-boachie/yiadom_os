#ifndef YIADOM_GDT_H
#define YIADOM_GDT_H

#include <stdint.h>

enum {
    GDT_KERNEL_CODE = 0x08, /* selector = entry index 1 * 8 bytes */
    GDT_KERNEL_DATA = 0x10, /* selector = entry index 2 * 8 bytes */
    GDT_USER_CODE = 0x1B,   /* entry 3, requested privilege 3 */
    GDT_USER_DATA = 0x23,   /* entry 4, requested privilege 3 */
    GDT_TSS = 0x28,         /* entry 5 */
};

void gdt_init(void);
/* The stack the CPU switches to when an interrupt arrives in ring 3. */
void gdt_set_kernel_stack(uint32_t top);
uint16_t gdt_current_code_selector(void);

#endif
