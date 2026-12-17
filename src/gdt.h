#ifndef YIADOM_GDT_H
#define YIADOM_GDT_H

#include <stdint.h>

enum {
    GDT_KERNEL_CODE = 0x08, /* selector = entry index 1 * 8 bytes */
    GDT_KERNEL_DATA = 0x10, /* selector = entry index 2 * 8 bytes */
};

void gdt_init(void);
uint16_t gdt_current_code_selector(void);

#endif
