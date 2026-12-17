#include "ata.h"
#include "io.h"

enum {
    BASE = 0x1F0, CONTROL = 0x3F6,
    REG_DATA = 0, REG_SECTOR_COUNT = 2, REG_LBA_LOW = 3, REG_LBA_MID = 4,
    REG_LBA_HIGH = 5, REG_DRIVE = 6, REG_STATUS = 7, REG_COMMAND = 7,
    STATUS_ERR = 0x01, STATUS_DRQ = 0x08, STATUS_DF = 0x20, STATUS_BSY = 0x80,
    CMD_READ = 0x20, CMD_WRITE = 0x30, CMD_FLUSH = 0xE7, CMD_IDENTIFY = 0xEC,
    TIMEOUT = 10000000,
};

static uint32_t sectors;

/* Reading the alternate status port four times takes about 400 ns, the
   time a drive needs before its status is meaningful. */
static void settle(void)
{
    for (int i = 0; i < 4; ++i)
        inb(CONTROL);
}

static int wait_not_busy(void)
{
    for (int i = 0; i < TIMEOUT; ++i)
        if (!(inb(BASE + REG_STATUS) & STATUS_BSY))
            return 1;
    return 0;
}

static int wait_data(void)
{
    for (int i = 0; i < TIMEOUT; ++i) {
        uint8_t status = inb(BASE + REG_STATUS);
        if (status & STATUS_BSY)
            continue;
        if (status & (STATUS_ERR | STATUS_DF))
            return 0;
        if (status & STATUS_DRQ)
            return 1;
    }
    return 0;
}

static void select_sector(uint32_t lba)
{
    outb(BASE + REG_DRIVE, (uint8_t)(0xE0 | ((lba >> 24) & 0x0F))); /* master, LBA */
    settle();
    outb(BASE + REG_SECTOR_COUNT, 1);
    outb(BASE + REG_LBA_LOW, (uint8_t)lba);
    outb(BASE + REG_LBA_MID, (uint8_t)(lba >> 8));
    outb(BASE + REG_LBA_HIGH, (uint8_t)(lba >> 16));
}

int ata_init(void)
{
    outb(CONTROL, 0x02); /* no disk interrupts: we poll */
    outb(BASE + REG_DRIVE, 0xA0);
    settle();
    outb(BASE + REG_SECTOR_COUNT, 0);
    outb(BASE + REG_LBA_LOW, 0);
    outb(BASE + REG_LBA_MID, 0);
    outb(BASE + REG_LBA_HIGH, 0);
    outb(BASE + REG_COMMAND, CMD_IDENTIFY);
    if (inb(BASE + REG_STATUS) == 0 || inb(BASE + REG_STATUS) == 0xFF)
        return 0; /* nothing on the bus */
    if (!wait_not_busy())
        return 0;
    if (inb(BASE + REG_LBA_MID) || inb(BASE + REG_LBA_HIGH))
        return 0; /* ATAPI (CD-ROM) or SATA, not a plain ATA disk */
    if (!wait_data())
        return 0;

    uint16_t identify[256];
    for (int i = 0; i < 256; ++i)
        identify[i] = inw(BASE + REG_DATA);
    sectors = (uint32_t)identify[60] | ((uint32_t)identify[61] << 16);
    return sectors > 0;
}

uint32_t ata_sector_count(void)
{
    return sectors;
}

int ata_read(uint32_t lba, uint32_t count, void *buffer)
{
    uint16_t *words = buffer;
    for (uint32_t s = 0; s < count; ++s) {
        if (lba + s >= sectors)
            return 0;
        select_sector(lba + s);
        outb(BASE + REG_COMMAND, CMD_READ);
        settle();
        if (!wait_data())
            return 0;
        for (int i = 0; i < 256; ++i)
            *words++ = inw(BASE + REG_DATA);
    }
    return 1;
}

int ata_write(uint32_t lba, uint32_t count, const void *buffer)
{
    const uint16_t *words = buffer;
    for (uint32_t s = 0; s < count; ++s) {
        if (lba + s >= sectors)
            return 0;
        select_sector(lba + s);
        outb(BASE + REG_COMMAND, CMD_WRITE);
        settle();
        if (!wait_data())
            return 0;
        for (int i = 0; i < 256; ++i)
            outw(BASE + REG_DATA, *words++);
        settle();
        if (!wait_not_busy())
            return 0;
    }
    /* Ask the drive to move its write cache to the platter (or file). */
    outb(BASE + REG_COMMAND, CMD_FLUSH);
    settle();
    return wait_not_busy();
}
