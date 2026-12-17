#ifndef YIADOM_ATA_H
#define YIADOM_ATA_H

#include <stdint.h>

/* The primary-master IDE disk, driven by polling (PIO, 28-bit LBA). */
enum { ATA_SECTOR_SIZE = 512 };

int ata_init(void);              /* 1 if a disk answered IDENTIFY */
uint32_t ata_sector_count(void);
int ata_read(uint32_t lba, uint32_t count, void *buffer);        /* 1 on success */
int ata_write(uint32_t lba, uint32_t count, const void *buffer); /* 1 on success */

#endif
