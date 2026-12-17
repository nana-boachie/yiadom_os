#include "paging.h"
#include "idt.h"
#include "kstring.h"
#include "pmm.h"

enum { IDENTITY_LIMIT = 0xC0000000u, FOUR_MIB = 0x400000 };

static uint32_t *page_directory;

int paging_map(uint32_t virtual_address, uint32_t physical_address, uint32_t flags)
{
    uint32_t dir_index = virtual_address >> 22;
    uint32_t table_index = (virtual_address >> 12) & 0x3FF;

    if (!(page_directory[dir_index] & PAGE_PRESENT)) {
        uint32_t table = pmm_alloc();
        if (!table)
            return 0;
        memset((void *)table, 0, PAGE_SIZE); /* page tables are identity-mapped */
        page_directory[dir_index] = table | PAGE_PRESENT | PAGE_WRITE;
    }
    uint32_t *table = (uint32_t *)(page_directory[dir_index] & ~0xFFFu);
    table[table_index] = (physical_address & ~0xFFFu) | flags | PAGE_PRESENT;
    __asm__ volatile("invlpg (%0)" : : "r"(virtual_address) : "memory");
    return 1;
}

void paging_init(void)
{
    page_directory = (uint32_t *)pmm_alloc();
    if (!page_directory)
        panic("paging: no memory for the page directory");
    memset(page_directory, 0, PAGE_SIZE);

    uint32_t limit = pmm_top_address();
    if (limit > IDENTITY_LIMIT)
        limit = IDENTITY_LIMIT;
    limit = (limit + FOUR_MIB - 1) & ~(uint32_t)(FOUR_MIB - 1);

    /* Start at 4 KiB: page 0 stays unmapped to catch null pointers. */
    for (uint32_t address = PAGE_SIZE; address < limit; address += PAGE_SIZE)
        if (!paging_map(address, address, PAGE_WRITE))
            panic("paging: out of memory while mapping RAM");

    __asm__ volatile("mov %0, %%cr3" : : "r"(page_directory) : "memory");
    uint32_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u | 0x00010000u; /* PG: paging, WP: honour read-only pages */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
}
