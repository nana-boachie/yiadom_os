//! The CMOS real-time clock (src/rtc.h). QEMU sets it to UTC by default.
use crate::c::{inb, outb, NoInterrupts};
use core::ffi::{c_char, CStr};

/// A C `struct rtc_time`.
#[repr(C)]
pub struct RtcTime {
    pub year: u32,
    pub month: u32,
    pub day: u32,
    pub hour: u32,
    pub minute: u32,
    pub second: u32,
    pub weekday: u32, // 0 = Sunday
}

const CMOS_ADDRESS: u16 = 0x70;
const CMOS_DATA: u16 = 0x71;
const REG_STATUS_A: u8 = 0x0A;
const REG_STATUS_B: u8 = 0x0B;
/// Second, minute, hour, day, month, year, century: the order read_raw keeps.
const REGISTERS: [u8; 7] = [0x00, 0x02, 0x04, 0x07, 0x08, 0x09, 0x32];

fn cmos(register: u8) -> u8 {
    // Selecting a register and reading it must not be split by a task
    // switch, or another reader could select a different register.
    let _off = NoInterrupts::new();
    unsafe {
        outb(CMOS_ADDRESS, 0x80 | register); // bit 7 keeps NMIs disabled
        inb(CMOS_DATA)
    }
}

fn read_raw() -> [u8; 7] {
    while cmos(REG_STATUS_A) & 0x80 != 0 {} // an update is in progress
    REGISTERS.map(cmos)
}

fn from_bcd(value: u8) -> u32 {
    (value & 0x0F) as u32 + (value >> 4) as u32 * 10
}

/// Sakamoto's method; valid for Gregorian dates.
fn weekday(mut year: u32, month: u32, day: u32) -> u32 {
    const OFFSETS: [u32; 12] = [0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4];
    if month < 3 {
        year -= 1;
    }
    (year + year / 4 - year / 100 + year / 400 + OFFSETS[(month - 1) as usize % 12] + day) % 7
}

#[no_mangle]
pub unsafe extern "C" fn rtc_read(time: *mut RtcTime) {
    // Read until two reads in a row agree, so no field changed midway.
    let mut a = read_raw();
    loop {
        let b = read_raw();
        if a == b {
            break;
        }
        a = b;
    }

    let status = cmos(REG_STATUS_B);
    let binary = status & 0x04 != 0;
    let hours24 = status & 0x02 != 0;
    let pm = a[2] & 0x80 != 0;
    a[2] &= 0x7F;

    let v = a.map(|x| if binary { x as u32 } else { from_bcd(x) });
    let mut hour = v[2];
    if !hours24 {
        hour %= 12;
        if pm {
            hour += 12;
        }
    }
    let month = if (1..=12).contains(&v[4]) { v[4] } else { 1 };
    let year = if (19..=30).contains(&v[6]) { v[6] * 100 } else { 2000 } + v[5];
    *time = RtcTime {
        year,
        month,
        day: v[3],
        hour,
        minute: v[1],
        second: v[0],
        weekday: weekday(year, month, v[3]),
    };
}

#[no_mangle]
pub extern "C" fn rtc_weekday_name(day: u32) -> *const c_char {
    const NAMES: [&CStr; 7] = [c"Sunday", c"Monday", c"Tuesday", c"Wednesday", c"Thursday", c"Friday", c"Saturday"];
    NAMES[(day % 7) as usize].as_ptr()
}
