//! The primary-master IDE disk, driven by polling (PIO, 28-bit LBA)
//! (src/ata.h).
use crate::c::{inb, inw, outb, outw};
use core::sync::atomic::{AtomicU32, Ordering};

const BASE: u16 = 0x1F0;
const CONTROL: u16 = 0x3F6;
const REG_DATA: u16 = BASE;
const REG_SECTOR_COUNT: u16 = BASE + 2;
const REG_LBA_LOW: u16 = BASE + 3;
const REG_LBA_MID: u16 = BASE + 4;
const REG_LBA_HIGH: u16 = BASE + 5;
const REG_DRIVE: u16 = BASE + 6;
const REG_STATUS: u16 = BASE + 7;
const REG_COMMAND: u16 = BASE + 7;
const STATUS_ERR: u8 = 0x01;
const STATUS_DRQ: u8 = 0x08;
const STATUS_DF: u8 = 0x20;
const STATUS_BSY: u8 = 0x80;
const CMD_READ: u8 = 0x20;
const CMD_WRITE: u8 = 0x30;
const CMD_FLUSH: u8 = 0xE7;
const CMD_IDENTIFY: u8 = 0xEC;
const TIMEOUT: u32 = 10_000_000;

static SECTORS: AtomicU32 = AtomicU32::new(0);

/// Reading the alternate status port four times takes about 400 ns, the
/// time a drive needs before its status is meaningful.
unsafe fn settle() {
    for _ in 0..4 {
        inb(CONTROL);
    }
}

unsafe fn wait_not_busy() -> bool {
    (0..TIMEOUT).any(|_| inb(REG_STATUS) & STATUS_BSY == 0)
}

unsafe fn wait_data() -> bool {
    for _ in 0..TIMEOUT {
        let status = inb(REG_STATUS);
        if status & STATUS_BSY != 0 {
            continue;
        }
        if status & (STATUS_ERR | STATUS_DF) != 0 {
            return false;
        }
        if status & STATUS_DRQ != 0 {
            return true;
        }
    }
    false
}

unsafe fn select_sector(lba: u32) {
    outb(REG_DRIVE, 0xE0 | ((lba >> 24) & 0x0F) as u8); // master, LBA
    settle();
    outb(REG_SECTOR_COUNT, 1);
    outb(REG_LBA_LOW, lba as u8);
    outb(REG_LBA_MID, (lba >> 8) as u8);
    outb(REG_LBA_HIGH, (lba >> 16) as u8);
}

/// 1 if a disk answered IDENTIFY.
#[no_mangle]
pub unsafe extern "C" fn ata_init() -> i32 {
    outb(CONTROL, 0x02); // no disk interrupts: we poll
    outb(REG_DRIVE, 0xA0);
    settle();
    outb(REG_SECTOR_COUNT, 0);
    outb(REG_LBA_LOW, 0);
    outb(REG_LBA_MID, 0);
    outb(REG_LBA_HIGH, 0);
    outb(REG_COMMAND, CMD_IDENTIFY);
    if inb(REG_STATUS) == 0 || inb(REG_STATUS) == 0xFF {
        return 0; // nothing on the bus
    }
    if !wait_not_busy() {
        return 0;
    }
    if inb(REG_LBA_MID) != 0 || inb(REG_LBA_HIGH) != 0 {
        return 0; // ATAPI (CD-ROM) or SATA, not a plain ATA disk
    }
    if !wait_data() {
        return 0;
    }
    let mut identify = [0u16; 256];
    for word in identify.iter_mut() {
        *word = inw(REG_DATA);
    }
    let sectors = identify[60] as u32 | (identify[61] as u32) << 16;
    SECTORS.store(sectors, Ordering::Relaxed);
    (sectors > 0) as i32
}

#[no_mangle]
pub extern "C" fn ata_sector_count() -> u32 {
    SECTORS.load(Ordering::Relaxed)
}

/// 1 on success.
#[no_mangle]
pub unsafe extern "C" fn ata_read(lba: u32, count: u32, buffer: *mut u16) -> i32 {
    let mut words = buffer;
    for s in 0..count {
        if lba + s >= ata_sector_count() {
            return 0;
        }
        select_sector(lba + s);
        outb(REG_COMMAND, CMD_READ);
        settle();
        if !wait_data() {
            return 0;
        }
        for _ in 0..256 {
            words.write_unaligned(inw(REG_DATA));
            words = words.add(1);
        }
    }
    1
}

/// 1 on success.
#[no_mangle]
pub unsafe extern "C" fn ata_write(lba: u32, count: u32, buffer: *const u16) -> i32 {
    let mut words = buffer;
    for s in 0..count {
        if lba + s >= ata_sector_count() {
            return 0;
        }
        select_sector(lba + s);
        outb(REG_COMMAND, CMD_WRITE);
        settle();
        if !wait_data() {
            return 0;
        }
        for _ in 0..256 {
            outw(REG_DATA, words.read_unaligned());
            words = words.add(1);
        }
        settle();
        if !wait_not_busy() {
            return 0;
        }
    }
    // Ask the drive to move its write cache to the platter (or file).
    outb(REG_COMMAND, CMD_FLUSH);
    settle();
    wait_not_busy() as i32
}
