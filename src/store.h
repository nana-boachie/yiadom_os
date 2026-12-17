#ifndef YIADOM_STORE_H
#define YIADOM_STORE_H

#include <stdint.h>

/* Keeps the in-memory filesystem on the disk.

   Sector 0 holds a header. The rest of the disk is split into two slots.
   Each save goes to the slot that is not current; only when it is fully
   written does the header switch to it. A save cut off halfway leaves the
   previous one intact, and checksums catch damaged data. */

enum store_status { STORE_NO_DISK, STORE_LOADED, STORE_FORMATTED, STORE_FAILED, STORE_SKIPPED };

enum store_status store_init(void); /* call after fs_init */
int store_sync(void);               /* 1 if saved or nothing to save */
int store_available(void);

struct store_info {
    uint32_t disk_bytes, slot_bytes, saved_bytes, generation;
    uint32_t saved_ms_ago; /* since the last successful save */
    int pending;           /* changes not yet on disk */
};
void store_get_info(struct store_info *info);

/* Saves automatically about once a second after anything changes. */
void store_start_autosave(void);

#endif
