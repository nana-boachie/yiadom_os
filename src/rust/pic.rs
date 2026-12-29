//! The two 8259 programmable interrupt controllers (src/pic.h).
use crate::c::{inb, outb};

const MASTER_COMMAND: u16 = 0x20;
const MASTER_DATA: u16 = 0x21;
const SLAVE_COMMAND: u16 = 0xA0;
const SLAVE_DATA: u16 = 0xA1;
const END_OF_INTERRUPT: u8 = 0x20;
const READ_ISR: u8 = 0x0B;

/// A write to an unused port gives the slow PIC time to settle.
unsafe fn io_wait() {
    outb(0x80, 0);
}

#[no_mangle]
pub extern "C" fn pic_init() {
    // By default IRQs 0-7 land on vectors 8-15, which collide with CPU
    // exceptions. Reinitialise both chips to use vectors 32-47.
    let steps: [(u16, u8); 8] = [
        (MASTER_COMMAND, 0x11),
        (SLAVE_COMMAND, 0x11),
        (MASTER_DATA, 32), // master vector offset
        (SLAVE_DATA, 40),  // slave vector offset
        (MASTER_DATA, 4),  // slave is on master IRQ 2
        (SLAVE_DATA, 2),   // slave cascade identity
        (MASTER_DATA, 0x01), // 8086 mode
        (SLAVE_DATA, 0x01),
    ];
    unsafe {
        for (port, value) in steps {
            outb(port, value);
            io_wait();
        }
        // Mask everything except the cascade line; drivers unmask their IRQ.
        outb(MASTER_DATA, 0xFB);
        outb(SLAVE_DATA, 0xFF);
    }
}

#[no_mangle]
pub extern "C" fn pic_unmask(irq: u32) {
    let (port, line) = if irq >= 8 { (SLAVE_DATA, irq - 8) } else { (MASTER_DATA, irq) };
    unsafe { outb(port, inb(port) & !(1u8 << line)) };
}

#[no_mangle]
pub extern "C" fn pic_send_eoi(irq: u32) {
    unsafe {
        if irq >= 8 {
            outb(SLAVE_COMMAND, END_OF_INTERRUPT);
        }
        outb(MASTER_COMMAND, END_OF_INTERRUPT);
    }
}

/// IRQ 7 and 15 can fire without a real device behind them. The in-service
/// register tells whether the interrupt is genuine.
#[no_mangle]
pub extern "C" fn pic_is_spurious(irq: u32) -> i32 {
    unsafe {
        if irq == 7 {
            outb(MASTER_COMMAND, READ_ISR);
            return (inb(MASTER_COMMAND) & 0x80 == 0) as i32;
        }
        if irq == 15 {
            outb(SLAVE_COMMAND, READ_ISR);
            if inb(SLAVE_COMMAND) & 0x80 == 0 {
                outb(MASTER_COMMAND, END_OF_INTERRUPT); // the master saw IRQ 2
                return 1;
            }
        }
    }
    0
}
