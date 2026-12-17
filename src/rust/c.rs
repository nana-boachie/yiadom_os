//! What Rust needs from the C side of the kernel.
use core::ffi::{c_char, c_void};

/// A C `struct task`: Rust only ever passes pointers to it around.
pub enum Task {}

extern "C" {
    pub fn kmalloc(size: usize) -> *mut c_void;
    pub fn kfree(pointer: *mut c_void);
    pub fn task_current() -> *mut Task;
    /// Sleeps until someone calls task_unblock; call with interrupts off.
    pub fn task_block();
    pub fn task_unblock(task: *mut Task);
    pub fn panic(message: *const c_char) -> !;
}

/// Turns interrupts off until it is dropped, then back to how they were
/// (irq_save / irq_restore in io.h). Nothing else can run meanwhile, so it
/// is how kernel data shared with interrupts and other tasks is guarded.
pub struct NoInterrupts(u32);

impl NoInterrupts {
    pub fn new() -> Self {
        let flags: u32;
        unsafe { core::arch::asm!("pushfd", "pop {}", "cli", out(reg) flags) };
        NoInterrupts(flags)
    }
}

impl Drop for NoInterrupts {
    fn drop(&mut self) {
        if self.0 & 0x200 != 0 {
            unsafe { core::arch::asm!("sti") };
        }
    }
}
