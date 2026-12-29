//! The programmable interval timer, ticking TIMER_HZ times a second
//! (src/timer.h). Each tick lets the scheduler switch tasks.
use core::sync::atomic::{AtomicU32, Ordering};

pub const TIMER_HZ: u32 = 100;
const PIT_FREQUENCY: u32 = 1_193_182;
const PIT_CHANNEL0: u16 = 0x40;
const PIT_COMMAND: u16 = 0x43;

/// A C `struct interrupt_frame`: the timer only passes it on.
pub enum InterruptFrame {}

extern "C" {
    fn irq_install(irq: u32, handler: extern "C" fn(*mut InterruptFrame) -> *mut InterruptFrame);
    fn scheduler_tick(frame: *mut InterruptFrame) -> *mut InterruptFrame;
}

static TICKS: AtomicU32 = AtomicU32::new(0);

extern "C" fn on_tick(frame: *mut InterruptFrame) -> *mut InterruptFrame {
    TICKS.fetch_add(1, Ordering::Relaxed);
    unsafe { scheduler_tick(frame) }
}

#[no_mangle]
pub extern "C" fn timer_init() {
    let divisor = PIT_FREQUENCY / TIMER_HZ;
    unsafe {
        crate::c::outb(PIT_COMMAND, 0x36); // channel 0, low then high byte, square wave
        crate::c::outb(PIT_CHANNEL0, divisor as u8);
        crate::c::outb(PIT_CHANNEL0, (divisor >> 8) as u8);
        irq_install(0, on_tick);
    }
}

#[no_mangle]
pub extern "C" fn timer_ticks() -> u32 {
    TICKS.load(Ordering::Relaxed)
}

#[no_mangle]
pub extern "C" fn timer_milliseconds() -> u32 {
    timer_ticks().wrapping_mul(1000 / TIMER_HZ)
}
