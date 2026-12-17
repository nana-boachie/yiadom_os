#ifndef YIADOM_PMM_H
#define YIADOM_PMM_H

#include <stdint.h>
#include "multiboot.h"

/* Physical memory manager: hands out 4 KiB frames, tracked in a bitmap. */
enum { PAGE_SIZE = 4096 };

void pmm_init(const struct multiboot_info *info);
uint32_t pmm_alloc(void); /* physical address, or 0 when memory is full */
void pmm_free(uint32_t address);
uint32_t pmm_free_bytes(void);
uint32_t pmm_total_bytes(void);
uint32_t pmm_top_address(void); /* end of the highest usable frame */

#endif
