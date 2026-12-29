#include "gdt.h"

/* One 8-byte segment descriptor. The base and limit are split into pieces
   for compatibility with the 286, which had smaller fields. */
struct gdt_entry {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_middle;
    uint8_t access;      /* present, privilege ring, code or data, read/write */
    uint8_t granularity; /* limit bits 16-19, 4 KiB units, 32-bit mode */
    uint8_t base_high;
} __attribute__((packed));

/* The value lgdt reads: table size minus one, then its address. */
struct gdt_pointer {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

/* The task state segment. Only esp0/ss0 matter: the stack the CPU loads
   when a ring 3 program is interrupted. An I/O map offset past the end
   means programs may not touch any I/O port. */
struct tss {
    uint32_t link, esp0, ss0, unused[22];
    uint16_t trap, io_map;
} __attribute__((packed));

static struct gdt_entry gdt[6];
static struct tss tss;
static struct gdt_pointer gdtr;

static void set_entry(int index, uint32_t base, uint32_t limit, uint8_t access,
                      uint8_t flags)
{
    gdt[index].limit_low = (uint16_t)(limit & 0xFFFF);
    gdt[index].base_low = (uint16_t)(base & 0xFFFF);
    gdt[index].base_middle = (uint8_t)((base >> 16) & 0xFF);
    gdt[index].access = access;
    gdt[index].granularity = (uint8_t)(((limit >> 16) & 0x0F) | (flags & 0xF0));
    gdt[index].base_high = (uint8_t)((base >> 24) & 0xFF);
}

void gdt_init(void)
{
    /* Flat memory: both segments start at 0 and cover all 4 GiB. */
    set_entry(0, 0, 0, 0, 0);                 /* the CPU requires a null entry */
    set_entry(1, 0, 0xFFFFF, 0x9A, 0xC0);     /* ring 0 code: execute/read */
    set_entry(2, 0, 0xFFFFF, 0x92, 0xC0);     /* ring 0 data: read/write */
    set_entry(3, 0, 0xFFFFF, 0xFA, 0xC0);     /* ring 3 code */
    set_entry(4, 0, 0xFFFFF, 0xF2, 0xC0);     /* ring 3 data */
    tss.ss0 = GDT_KERNEL_DATA;
    tss.io_map = sizeof tss;
    set_entry(5, (uint32_t)&tss, sizeof tss - 1, 0x89, 0x00); /* available TSS */

    gdtr.limit = sizeof gdt - 1;
    gdtr.base = (uint32_t)&gdt;

    /* lgdt only records where the table is. Segment registers keep their old
       cached values until reloaded, so a far jump reloads CS and moves reload
       the data segment registers. DS, ES, FS and GS hold the ring 3 data
       segment (the kernel may use it too), so they never need changing when
       entering or leaving a program; SS must match the ring, so it stays
       the kernel's. */
    __asm__ volatile(
        "lgdt %0\n\t"
        "ljmp $0x08, $1f\n"
        "1:\n\t"
        "mov $0x23, %%ax\n\t"
        "mov %%ax, %%ds\n\t"
        "mov %%ax, %%es\n\t"
        "mov %%ax, %%fs\n\t"
        "mov %%ax, %%gs\n\t"
        "mov $0x10, %%ax\n\t"
        "mov %%ax, %%ss\n\t"
        "mov $0x28, %%ax\n\t"
        "ltr %%ax\n\t"
        :
        : "m"(gdtr)
        : "eax", "memory");
}

void gdt_set_kernel_stack(uint32_t top)
{
    tss.esp0 = top;
}

uint16_t gdt_current_code_selector(void)
{
    uint16_t cs;
    __asm__ volatile("mov %%cs, %0" : "=r"(cs));
    return cs;
}
