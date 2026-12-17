#ifndef YIADOM_HEAP_H
#define YIADOM_HEAP_H

#include <stddef.h>
#include <stdint.h>

/* Kernel heap at 0xD0000000, grown one page at a time. Allocations are
   16-byte aligned. */
void *kmalloc(size_t size);
void *kzalloc(size_t size);
void kfree(void *pointer);

struct heap_stats {
    uint32_t mapped_bytes, used_bytes, free_bytes, blocks;
};
void heap_get_stats(struct heap_stats *stats);

#endif
