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
    /// A free 4 KiB frame of RAM (its physical address, which is also its
    /// address in the kernel: RAM is mapped 1:1), or 0 when memory is full.
    pub fn pmm_alloc() -> u32;
    pub fn paging_map(virtual_address: u32, physical_address: u32, flags: u32) -> i32;
    pub fn task_create(name: *const c_char, entry: extern "C" fn()) -> *mut Task;
    pub fn task_sleep(milliseconds: u32);
    pub fn timer_milliseconds() -> u32;
}

pub const PAGE_SIZE: u32 = 4096;

pub unsafe fn outl(port: u16, value: u32) {
    core::arch::asm!("out dx, eax", in("dx") port, in("eax") value);
}

pub unsafe fn inl(port: u16) -> u32 {
    let value: u32;
    core::arch::asm!("in eax, dx", out("eax") value, in("dx") port);
    value
}

/// A 32-bit register of PCI device `device` on bus 0.
pub unsafe fn pci_read(device: u32, register: u32) -> u32 {
    outl(0xCF8, 0x8000_0000 | device << 11 | register);
    inl(0xCFC)
}

pub unsafe fn pci_write(device: u32, register: u32, value: u32) {
    outl(0xCF8, 0x8000_0000 | device << 11 | register);
    outl(0xCFC, value);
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
