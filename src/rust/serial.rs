//! The COM1 serial port (src/serial.h). Every line the console prints is
//! mirrored here, which makes headless testing and logging possible (QEMU:
//! `-serial stdio` or `-serial file:log.txt`).
use crate::c::{inb, outb};
use core::ffi::c_char;

const COM1: u16 = 0x3F8;

#[no_mangle]
pub extern "C" fn serial_init() {
    unsafe {
        outb(COM1 + 1, 0x00); // no serial interrupts
        outb(COM1 + 3, 0x80); // expose the baud rate divisor
        outb(COM1, 0x03); // 115200 / 3 = 38400 baud
        outb(COM1 + 1, 0x00);
        outb(COM1 + 3, 0x03); // 8 data bits, no parity, 1 stop bit
        outb(COM1 + 2, 0xC7); // enable and clear the FIFOs
        outb(COM1 + 4, 0x0B);
    }
}

fn raw(c: u8) {
    unsafe {
        while inb(COM1 + 5) & 0x20 == 0 {} // wait until it can take a byte
        outb(COM1, c);
    }
}

#[no_mangle]
pub extern "C" fn serial_putc(c: c_char) {
    let c = c as u8;
    if c == b'\n' {
        raw(b'\r');
    }
    if c == 8 {
        // backspace: step back and blank the character
        raw(8);
        raw(b' ');
    }
    raw(c);
}
