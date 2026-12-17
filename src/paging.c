#include "paging.h"
#include "idt.h"
#include "io.h"
#include "kstring.h"
#include "pmm.h"

enum { IDENTITY_LIMIT = USER_BASE, FOUR_MIB = 0x400000, MAX_DIRECTORIES = 8 };

static uint32_t *page_directory;
static uint32_t *loaded;                      /* directory now in CR3 */
static uint32_t *directories[MAX_DIRECTORIES]; /* live program directories */

/* Finds (or with `create`, adds) the page table for an address. */
static uint32_t *table_for(uint32_t *dir, uint32_t virtual_address, int create, uint32_t flags)
{
    uint32_t index = virtual_address >> 22;
    if (!(dir[index] & PAGE_PRESENT)) {
        if (!create)
            return 0;
        uint32_t table = pmm_alloc();
        if (!table)
            return 0;
        memset((void *)table, 0, PAGE_SIZE); /* page tables are identity-mapped */
        dir[index] = table | PAGE_PRESENT | PAGE_WRITE | flags;
        /* A new kernel table: every program directory must see it too,
           since interrupts run on kernel stacks that may live there. */
        if (dir == page_directory)
            for (int i = 0; i < MAX_DIRECTORIES; ++i)
                if (directories[i])
                    directories[i][index] = dir[index];
    }
    return (uint32_t *)(dir[index] & ~0xFFFu);
}

int paging_map(uint32_t virtual_address, uint32_t physical_address, uint32_t flags)
{
    uint32_t irq = irq_save();
    uint32_t *table = table_for(page_directory, virtual_address, 1, 0);
    if (table) {
        table[(virtual_address >> 12) & 0x3FF] = (physical_address & ~0xFFFu) | flags | PAGE_PRESENT;
        __asm__ volatile("invlpg (%0)" : : "r"(virtual_address) : "memory");
    }
    irq_restore(irq);
    return table != 0;
}

uint32_t *paging_new_directory(void)
{
    uint32_t irq = irq_save();
    uint32_t *dir = 0;
    for (int i = 0; i < MAX_DIRECTORIES && !dir; ++i) {
        if (directories[i])
            continue;
        dir = (uint32_t *)pmm_alloc();
        if (dir) {
            memcpy(dir, page_directory, PAGE_SIZE); /* share the kernel's tables */
            directories[i] = dir;
        }
        break;
    }
    irq_restore(irq);
    return dir;
}

void paging_free_directory(uint32_t *dir)
{
    for (uint32_t i = USER_BASE >> 22; i < USER_TOP >> 22; ++i) {
        if (!(dir[i] & PAGE_PRESENT))
            continue;
        uint32_t *table = (uint32_t *)(dir[i] & ~0xFFFu);
        for (int j = 0; j < 1024; ++j)
            if (table[j] & PAGE_PRESENT)
                pmm_free(table[j] & ~0xFFFu);
        pmm_free((uint32_t)table);
    }
    uint32_t irq = irq_save();
    for (int i = 0; i < MAX_DIRECTORIES; ++i)
        if (directories[i] == dir)
            directories[i] = 0;
    irq_restore(irq);
    pmm_free((uint32_t)dir);
}

int paging_map_user(uint32_t *dir, uint32_t virtual_address, int writable)
{
    uint32_t *table = table_for(dir, virtual_address, 1, PAGE_USER);
    uint32_t frame = table ? pmm_alloc() : 0;
    if (!frame)
        return 0;
    memset((void *)frame, 0, PAGE_SIZE);
    table[(virtual_address >> 12) & 0x3FF] =
        frame | PAGE_PRESENT | PAGE_USER | (writable ? PAGE_WRITE : 0);
    return 1;
}

uint32_t paging_physical(uint32_t *dir, uint32_t virtual_address)
{
    uint32_t *table = table_for(dir, virtual_address, 0, 0);
    uint32_t entry = table ? table[(virtual_address >> 12) & 0x3FF] : 0;
    return entry & PAGE_PRESENT ? (entry & ~0xFFFu) | (virtual_address & 0xFFF) : 0;
}

void paging_switch(uint32_t *dir)
{
    if (!dir)
        dir = page_directory;
    if (dir != loaded) {
        loaded = dir;
        __asm__ volatile("mov %0, %%cr3" : : "r"(dir) : "memory");
    }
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

    paging_switch(0);
    uint32_t cr0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 |= 0x80000000u | 0x00010000u; /* PG: paging, WP: honour read-only pages */
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
}
