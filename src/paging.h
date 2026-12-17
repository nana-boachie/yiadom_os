#ifndef YIADOM_PAGING_H
#define YIADOM_PAGING_H

#include <stdint.h>

enum { PAGE_PRESENT = 1, PAGE_WRITE = 2, PAGE_USER = 4 };

/* Identity-maps all usable RAM (virtual address = physical address) except
   page 0, so null pointer accesses fault, then turns paging on. */
void paging_init(void);
/* Returns 0 if a page table could not be allocated. */
int paging_map(uint32_t virtual_address, uint32_t physical_address, uint32_t flags);

#endif
