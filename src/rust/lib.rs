//! The parts of the Yiadom kernel written in Rust.
//!
//! The kernel is moving from C to Rust one module at a time. build.ps1
//! compiles this crate into a static library that is linked together with
//! the C files. Each module exports exactly the functions its C header
//! (src/<module>.h) declares, so C code calls it without knowing.
#![no_std]

mod c; // the C functions and helpers Rust calls
mod ai;
mod ata;
mod calc;
mod commands;
mod console;
mod cpu;
mod desktop;
mod e1000;
mod fs;
mod gdt;
mod gfx;
mod heap;
mod kstring;
mod net;
mod paging;
mod pic;
mod pipe;
mod pmm;
mod rtc;
mod serial;
mod shell;
mod tcp;
mod timer;

/// Rust code that hits a bug (an index out of range, say) ends up here.
/// It doesn't format the details: that would pull in core::fmt, ~15 KB.
#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    unsafe { c::panic(c"Rust code panicked".as_ptr()) }
}
