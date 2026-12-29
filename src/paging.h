#ifndef YIADOM_PAGING_H
#define YIADOM_PAGING_H

#include <stdint.h>

enum { PAGE_PRESENT = 1, PAGE_WRITE = 2, PAGE_USER = 4 };

/* Identity-maps all usable RAM (virtual address = physical address) except
   page 0, so null pointer accesses fault, then turns paging on. */
void paging_init(void);
/* Maps one page in the kernel's directory, which every program shares above
   USER_TOP. Returns 0 if a page table could not be allocated. */
int paging_map(uint32_t virtual_address, uint32_t physical_address, uint32_t flags);

/* Programs live between USER_BASE and USER_TOP; the kernel's RAM map below
   and its heap above are shared by every directory but not user-accessible. */
#define USER_BASE 0x40000000u
#define USER_TOP 0xC0000000u

uint32_t *paging_new_directory(void);       /* 0 if out of memory or slots */
void paging_free_directory(uint32_t *dir);  /* frees all user pages too */
int paging_map_user(uint32_t *dir, uint32_t virtual_address, int writable); /* fresh zeroed page */
uint32_t paging_physical(uint32_t *dir, uint32_t virtual_address);         /* 0 if unmapped */
void paging_switch(uint32_t *dir);          /* 0 = the kernel's directory */

#endif
