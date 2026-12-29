#include "heap.h"
#include "idt.h"
#include "io.h"
#include "kstring.h"
#include "paging.h"
#include "pmm.h"

/* #define, not enum: C99 enum constants must fit in an int. */
#define HEAP_START 0xD0000000u
#define HEAP_LIMIT 0xE0000000u
enum { MAGIC = 0x59A0B10C };

/* Blocks sit back to back in address order: a header, then the payload. */
struct block {
    uint32_t size; /* payload bytes */
    uint32_t free;
    struct block *next;
    uint32_t magic;
};

static struct block *first;
static uint32_t heap_break = HEAP_START;  /* end of the last block */
static uint32_t heap_mapped = HEAP_START; /* end of the mapped pages */

static int extend(uint32_t bytes)
{
    if (bytes > HEAP_LIMIT - heap_break)
        return 0;
    uint32_t wanted = heap_break + bytes;
    while (heap_mapped < wanted) {
        uint32_t frame = pmm_alloc();
        if (!frame || !paging_map(heap_mapped, frame, PAGE_WRITE)) {
            if (frame)
                pmm_free(frame);
            return 0;
        }
        heap_mapped += PAGE_SIZE;
    }
    heap_break = wanted;
    return 1;
}

void *kmalloc(size_t size)
{
    if (!size || size > HEAP_LIMIT - HEAP_START)
        return 0;
    uint32_t need = ((uint32_t)size + 15) & ~15u;
    uint32_t flags = irq_save();

    struct block *b = first, *last = 0;
    for (; b; last = b, b = b->next)
        if (b->free && b->size >= need)
            break;

    if (!b) {
        if (last && last->free) {
            if (!extend(need - last->size))
                goto fail;
            last->size = need;
            b = last;
        } else {
            if (!extend((uint32_t)sizeof(struct block) + need))
                goto fail;
            b = (struct block *)(heap_break - sizeof(struct block) - need);
            b->size = need;
            b->next = 0;
            b->magic = MAGIC;
            if (last)
                last->next = b;
            else
                first = b;
        }
    }

    if (b->size >= need + sizeof(struct block) + 16) {
        struct block *rest = (struct block *)((uint8_t *)(b + 1) + need);
        rest->size = b->size - need - (uint32_t)sizeof(struct block);
        rest->free = 1;
        rest->next = b->next;
        rest->magic = MAGIC;
        b->next = rest;
        b->size = need;
    }
    b->free = 0;
    irq_restore(flags);
    return b + 1;

fail:
    irq_restore(flags);
    return 0;
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p)
        memset(p, 0, size);
    return p;
}

void kfree(void *pointer)
{
    if (!pointer)
        return;
    struct block *b = (struct block *)pointer - 1;
    if (b->magic != MAGIC || b->free)
        panic("kfree: invalid or double free");

    uint32_t flags = irq_save();
    b->free = 1;
    /* Merge neighbouring free blocks so space can be reused for larger
       allocations. */
    for (struct block *x = first; x;) {
        if (x->free && x->next && x->next->free) {
            x->size += (uint32_t)sizeof(struct block) + x->next->size;
            x->next = x->next->next;
        } else {
            x = x->next;
        }
    }
    irq_restore(flags);
}

void heap_get_stats(struct heap_stats *stats)
{
    uint32_t flags = irq_save();
    stats->mapped_bytes = heap_mapped - HEAP_START;
    stats->used_bytes = stats->free_bytes = stats->blocks = 0;
    for (struct block *b = first; b; b = b->next) {
        ++stats->blocks;
        if (b->free)
            stats->free_bytes += b->size;
        else
            stats->used_bytes += b->size;
    }
    irq_restore(flags);
}
