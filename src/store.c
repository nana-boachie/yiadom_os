#include "store.h"
#include "ai.h"
#include "ata.h"
#include "fs.h"
#include "heap.h"
#include "io.h"
#include "kprintf.h"
#include "kstring.h"
#include "task.h"
#include "timer.h"

enum { VERSION = 1, AUTOSAVE_MS = 1000 };
static const char MAGIC[8] = {'Y', 'I', 'A', 'D', 'O', 'M', 'F', 'S'};

struct slot {
    uint32_t length, checksum, generation, reserved;
};

struct header {
    char magic[8];
    uint32_t version;
    uint32_t active; /* which slot holds the newest save */
    struct slot slots[2];
    uint32_t header_checksum;
    uint8_t padding[ATA_SECTOR_SIZE - 8 - 4 - 4 - 2 * 16 - 4];
} __attribute__((packed));

/* The header must fill one sector: if not, this array's size is negative
   and the compiler stops here (C99 has no static assertions). */
typedef char header_fills_a_sector[sizeof(struct header) == ATA_SECTOR_SIZE ? 1 : -1];

static int available;
static uint32_t slot_sectors;
static struct header current;
static uint32_t saved_changes;  /* fs_change_count() at the last save */
static uint32_t saved_at_ms;
static volatile int busy;

/* FNV-1a: small and good enough to notice damaged data. */
static uint32_t checksum(const void *data, uint32_t length)
{
    const uint8_t *bytes = data;
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < length; ++i) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static uint32_t header_checksum(const struct header *h)
{
    return checksum(h, (uint32_t)((const char *)&h->header_checksum - (const char *)h));
}

static uint32_t slot_start(uint32_t slot)
{
    return 1 + slot * slot_sectors;
}

static uint32_t sectors_for(uint32_t bytes)
{
    return (bytes + ATA_SECTOR_SIZE - 1) / ATA_SECTOR_SIZE;
}

/* Disk transfers go a whole number of sectors; pad with zeros. */
static char *sector_buffer(const char *data, uint32_t length)
{
    uint32_t size = sectors_for(length) * ATA_SECTOR_SIZE;
    char *buffer = kzalloc(size ? size : ATA_SECTOR_SIZE);
    if (buffer && length)
        memcpy(buffer, data, length);
    return buffer;
}

static int load_slot(uint32_t slot)
{
    const struct slot *s = &current.slots[slot];
    if (!s->generation || s->length > slot_sectors * ATA_SECTOR_SIZE)
        return 0;
    char *buffer = kmalloc(sectors_for(s->length) * ATA_SECTOR_SIZE + 1);
    if (!buffer)
        return 0;
    int ok = ata_read(slot_start(slot), sectors_for(s->length), buffer) &&
             checksum(buffer, s->length) == s->checksum &&
             fs_deserialize(buffer, s->length);
    kfree(buffer);
    return ok;
}

static void acquire(void)
{
    for (;;) {
        uint32_t flags = irq_save();
        if (!busy) {
            busy = 1;
            irq_restore(flags);
            return;
        }
        irq_restore(flags);
        task_yield();
    }
}

static void release(void)
{
    busy = 0;
}

/* Writes the tree to the inactive slot, then points the header at it. */
static int save(void)
{
    char *data;
    uint32_t length, changes;
    if (fs_serialize(&data, &length, &changes) != FS_OK)
        return 0;
    if (length > slot_sectors * ATA_SECTOR_SIZE) {
        kfree(data);
        kprintf("\n[disk] files are too large for the disk (%u KiB max)\n",
                slot_sectors / 2);
        return 0;
    }
    char *buffer = sector_buffer(data, length);
    uint32_t sum = checksum(data, length);
    kfree(data);
    if (!buffer)
        return 0;

    uint32_t target = current.active ^ 1;
    int ok = ata_write(slot_start(target), sectors_for(length) ? sectors_for(length) : 1, buffer);
    kfree(buffer);
    if (!ok)
        return 0;

    struct header next = current;
    uint32_t newest = current.slots[0].generation > current.slots[1].generation
                          ? current.slots[0].generation : current.slots[1].generation;
    next.slots[target].length = length;
    next.slots[target].checksum = sum;
    next.slots[target].generation = newest + 1;
    next.active = target;
    next.header_checksum = header_checksum(&next);
    if (!ata_write(0, 1, &next))
        return 0;

    current = next;
    saved_changes = changes;
    saved_at_ms = timer_milliseconds();
    return 1;
}

enum store_status store_init(void)
{
    if (!ata_init() || ata_sector_count() < 16)
        return STORE_NO_DISK;
    available = 1;
    slot_sectors = (ata_sector_count() - 1) / 2;

    if (ata_read(0, 1, &current) && !memcmp(current.magic, MAGIC, sizeof MAGIC) &&
        current.version == VERSION && current.header_checksum == header_checksum(&current)) {
        /* Try the newest save first, then the older one. */
        uint32_t first = current.active & 1;
        int fallback = 0;
        uint32_t loaded = first;
        if (!load_slot(first)) {
            loaded = first ^ 1;
            fallback = 1;
            if (!load_slot(loaded))
                goto format;
        }
        current.active = loaded;
        saved_at_ms = timer_milliseconds();
        saved_changes = fs_change_count();
        if (fallback) {
            /* The newest save was damaged. Save again right away so the
               damaged slot is replaced and two good copies exist. */
            --saved_changes;
            kprintf("  [warn] Newest save was damaged; loaded the previous one\n");
        }
        return STORE_LOADED;
    }

format:
    /* A blank or unreadable disk: format it with the current tree. */
    memset(&current, 0, sizeof current);
    memcpy(current.magic, MAGIC, sizeof MAGIC);
    current.version = VERSION;
    current.active = 1; /* so the first save goes to slot 0 */
    if (!save()) {
        available = 0;
        return STORE_FAILED;
    }
    return STORE_FORMATTED;
}

int store_available(void)
{
    return available;
}

int store_sync(void)
{
    if (!available)
        return 0;
    acquire();
    int ok = fs_change_count() == saved_changes || save();
    release();
    return ok;
}

void store_get_info(struct store_info *info)
{
    memset(info, 0, sizeof *info);
    if (!available)
        return;
    info->disk_bytes = ata_sector_count() * ATA_SECTOR_SIZE;
    info->slot_bytes = slot_sectors * ATA_SECTOR_SIZE;
    info->saved_bytes = current.slots[current.active].length;
    info->generation = current.slots[current.active].generation;
    info->saved_ms_ago = timer_milliseconds() - saved_at_ms;
    info->pending = fs_change_count() != saved_changes;
}

static void autosave_task(void)
{
    int reported = 0;
    for (;;) {
        task_sleep(AUTOSAVE_MS);
        ai_save(0);
        if (fs_change_count() == saved_changes)
            continue;
        if (store_sync()) {
            reported = 0;
        } else if (!reported) {
            kprintf("\n[disk] could not save changes; will keep trying\n");
            reported = 1;
        }
    }
}

void store_start_autosave(void)
{
    if (available)
        task_create("autosave", autosave_task);
}
