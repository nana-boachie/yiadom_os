#ifndef YIADOM_MULTIBOOT_H
#define YIADOM_MULTIBOOT_H

#include <stdint.h>

enum {
    MULTIBOOT_BOOT_MAGIC = 0x2BADB002,
    MULTIBOOT_INFO_MEMORY = 1u << 0,
    MULTIBOOT_INFO_CMDLINE = 1u << 2,
    MULTIBOOT_INFO_MEMORY_MAP = 1u << 6,
    MULTIBOOT_INFO_LOADER_NAME = 1u << 9,
    MULTIBOOT_MEMORY_AVAILABLE = 1,
};

/* The structure the bootloader leaves in memory; pointer arrives in ebx. */
struct multiboot_info {
    uint32_t flags;
    uint32_t mem_lower, mem_upper; /* KiB below 1 MiB and above 1 MiB */
    uint32_t boot_device;
    uint32_t cmdline;
    uint32_t mods_count, mods_addr;
    uint32_t syms[4];
    uint32_t mmap_length, mmap_addr;
    uint32_t drives_length, drives_addr;
    uint32_t config_table;
    uint32_t boot_loader_name;
} __attribute__((packed));

/* `size` excludes itself, so the next entry is at entry + size + 4. */
struct multiboot_mmap_entry {
    uint32_t size;
    uint64_t addr;
    uint64_t len;
    uint32_t type;
} __attribute__((packed));

#endif
