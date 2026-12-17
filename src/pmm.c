#include "pmm.h"
#include "io.h"
#include "kstring.h"

/* Only RAM below 1 GiB is used: the kernel maps it 1:1 there, and the space
   above belongs to programs (1-3 GiB) and the kernel heap. */
#define MAX_FRAMES 0x40000u

extern char kernel_end[];

/* 1 bit per frame, 1 = in use. Placed just after the kernel and sized for
   the RAM actually present: 1 KiB covers 32 MiB. */
static uint32_t *bitmap;
static uint32_t free_frames, usable_frames, top_frame, next_hint, top_limit;

static int is_used(uint32_t frame)
{
    return (bitmap[frame / 32] >> (frame % 32)) & 1;
}

static void set_used(uint32_t frame)
{
    bitmap[frame / 32] |= 1u << (frame % 32);
}

static void set_free(uint32_t frame)
{
    bitmap[frame / 32] &= ~(1u << (frame % 32));
}

static void release_range(uint64_t address, uint64_t length)
{
    uint64_t first = (address + PAGE_SIZE - 1) >> 12; /* whole frames only */
    uint64_t end = (address + length) >> 12;
    if (end > top_limit)
        end = top_limit;
    for (uint64_t f = first; f < end; ++f) {
        uint32_t frame = (uint32_t)f;
        if (is_used(frame)) {
            set_free(frame);
            ++free_frames;
            ++usable_frames;
        }
        if (frame + 1 > top_frame)
            top_frame = frame + 1;
    }
}

static uint32_t highest_frame(const struct multiboot_info *info)
{
    uint64_t top = 0;
    if (info->flags & MULTIBOOT_INFO_MEMORY_MAP) {
        uint32_t entry = info->mmap_addr;
        uint32_t end = info->mmap_addr + info->mmap_length;
        while (entry < end) {
            const struct multiboot_mmap_entry *e = (const void *)entry;
            if (e->type == MULTIBOOT_MEMORY_AVAILABLE && e->addr + e->len > top)
                top = e->addr + e->len;
            entry += e->size + 4;
        }
    } else if (info->flags & MULTIBOOT_INFO_MEMORY) {
        top = 0x100000 + (uint64_t)info->mem_upper * 1024;
    }
    top >>= 12;
    return top > MAX_FRAMES ? MAX_FRAMES : (uint32_t)top;
}

void pmm_init(const struct multiboot_info *info)
{
    uint32_t frames = highest_frame(info);
    uint32_t bitmap_bytes = (frames + 31) / 32 * 4;
    bitmap = (uint32_t *)(((uint32_t)kernel_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1));
    memset(bitmap, 0xFF, bitmap_bytes);
    top_limit = frames;

    if (info->flags & MULTIBOOT_INFO_MEMORY_MAP) {
        uint32_t entry = info->mmap_addr;
        uint32_t end = info->mmap_addr + info->mmap_length;
        while (entry < end) {
            const struct multiboot_mmap_entry *e = (const void *)entry;
            if (e->type == MULTIBOOT_MEMORY_AVAILABLE)
                release_range(e->addr, e->len);
            entry += e->size + 4;
        }
    } else if (info->flags & MULTIBOOT_INFO_MEMORY) {
        release_range(0x100000, (uint64_t)info->mem_upper * 1024);
    }

    /* Keep the first 1 MiB (BIOS data, VGA memory, the Multiboot info),
       the kernel image and the bitmap itself. */
    uint32_t kernel_frames = ((uint32_t)bitmap + bitmap_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    for (uint32_t frame = 0; frame < kernel_frames && frame < frames; ++frame) {
        if (!is_used(frame)) {
            set_used(frame);
            --free_frames;
        }
    }
    next_hint = kernel_frames;
}

uint32_t pmm_alloc(void)
{
    uint32_t flags = irq_save();
    uint32_t words = (top_frame + 31) / 32;
    for (uint32_t pass = 0; pass < 2; ++pass) {
        for (uint32_t w = (pass ? 0 : next_hint / 32); w < words; ++w) {
            if (bitmap[w] == 0xFFFFFFFFu)
                continue;
            for (uint32_t bit = 0; bit < 32; ++bit) {
                uint32_t frame = w * 32 + bit;
                if (frame < top_frame && !is_used(frame)) {
                    set_used(frame);
                    --free_frames;
                    next_hint = frame + 1;
                    irq_restore(flags);
                    return frame * PAGE_SIZE;
                }
            }
        }
    }
    irq_restore(flags);
    return 0;
}

void pmm_free(uint32_t address)
{
    uint32_t frame = address / PAGE_SIZE;
    uint32_t flags = irq_save();
    if (frame < top_frame && is_used(frame)) {
        set_free(frame);
        ++free_frames;
        if (frame < next_hint)
            next_hint = frame;
    }
    irq_restore(flags);
}

uint32_t pmm_free_bytes(void)
{
    return free_frames * PAGE_SIZE;
}

uint32_t pmm_total_bytes(void)
{
    return usable_frames * PAGE_SIZE;
}

uint32_t pmm_top_address(void)
{
    return top_frame * PAGE_SIZE;
}
