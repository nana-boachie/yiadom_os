//! What Rust needs from the C side of the kernel.
use core::ffi::{c_char, c_void};

/// A C `struct task`: Rust only ever passes pointers to it around.
pub enum Task {}

extern "C" {
    pub fn kmalloc(size: usize) -> *mut c_void;
    pub fn kfree(pointer: *mut c_void);
    pub fn kzalloc(size: usize) -> *mut c_void;
    pub fn task_current() -> *mut Task;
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

// ---- for the shell and its commands (shell.rs, commands.rs) -----------------

/// The console and the desktop are Rust's own (console.rs, desktop.rs).
pub use crate::console::{
    console_capture, console_capture_get, console_cell_at, console_clear, console_close_own, console_closing,
    console_column, console_draw, console_draw_color, console_get_color, console_output_count, console_place_cursor,
    console_put, console_putc, console_set_color, console_set_column, console_set_shell, console_shell, console_size,
    console_status, console_take_start_command, console_write, Terminal, TaskWait,
};
pub use crate::desktop::desktop_active;

/// A C `struct pipe` (pipe.c): Rust only passes pointers to it around.
pub enum Pipe {}
pub use crate::fs::Node;

/// The first fields of a C `struct task`, all `ps` reads.
#[repr(C)]
pub struct TaskHead {
    pub id: u32,
    pub name: [u8; 16],
    pub state: u32,
    pub saved_esp: u32,
    pub stack: *mut c_void,
    pub wake_tick: u32,
    pub cpu_ticks: u32,
}

/// All of a C `struct task` (task.h); console.h checks where `term` is.
#[repr(C)]
pub struct TaskFields {
    pub head: TaskHead,
    pub page_directory: *mut u32,
    pub brk: u32,
    pub waiter: *mut Task,
    pub wait: *mut TaskWait,
    pub term: *mut Terminal,
    pub next: *mut Task,
}
const _: () = assert!(core::mem::offset_of!(TaskFields, term) == 56);

#[repr(C)]
pub struct RtcTime {
    pub year: u32,
    pub month: u32,
    pub day: u32,
    pub hour: u32,
    pub minute: u32,
    pub second: u32,
    pub weekday: u32,
}

#[repr(C)]
pub struct CpuInfo {
    pub vendor: [u8; 13],
    pub brand: [u8; 49],
    pub family: u32,
    pub model: u32,
    pub stepping: u32,
    pub features_edx: u32,
    pub features_ecx: u32,
    pub has_cpuid: i32,
}

#[repr(C)]
pub struct HeapStats {
    pub mapped_bytes: u32,
    pub used_bytes: u32,
    pub free_bytes: u32,
    pub blocks: u32,
}

#[repr(C)]
pub struct StoreInfo {
    pub disk_bytes: u32,
    pub slot_bytes: u32,
    pub saved_bytes: u32,
    pub generation: u32,
    pub saved_ms_ago: u32,
    pub pending: i32,
}

#[repr(C)]
pub struct MouseState {
    pub x: i32,
    pub y: i32,
    pub buttons: u32,
    pub events: u32,
}

pub type CaptureFn = Option<unsafe extern "C" fn(c: c_char, context: *mut c_void)>;

extern "C" {
    pub fn calc_evaluate(text: *const c_char, result: *mut i32, error: *mut *const c_char) -> i32;
    pub fn pipe_new(limit: u32) -> *mut Pipe;
    pub fn pipe_from(data: *const u8, length: u32) -> *mut Pipe;
    pub fn pipe_open(pipe: *mut Pipe, writer: i32);
    pub fn pipe_close(pipe: *mut Pipe, writer: i32);
    pub fn pipe_read(pipe: *mut Pipe, buffer: *mut u8, capacity: u32) -> i32;
    pub fn pipe_write(pipe: *mut Pipe, data: *const u8, length: u32) -> i32;
    pub fn pipe_failed(pipe: *const Pipe) -> i32;
    pub fn kprintf(format: *const c_char, ...);
    pub fn ksnprintf(out: *mut c_char, size: usize, format: *const c_char, ...) -> i32;
    pub fn serial_putc(c: c_char);


    pub fn keyboard_getkey_or(stop: extern "C" fn() -> i32) -> i32;

    pub fn process_has_news() -> i32;
    pub fn process_report();
    pub fn process_group_new() -> u32;
    pub fn process_add(group: u32, cwd: *mut Node, argc: i32, argv: *mut *mut c_char, input: *mut Pipe,
                       output: *mut Pipe, redirect: *const c_char, append: i32) -> i32;
    pub fn process_group_cancel(group: u32);
    pub fn process_group_start(group: u32, background: i32) -> i32;
    pub fn process_group_wait(group: u32) -> i32;
    pub fn process_group_interrupted(group: u32) -> i32;
    pub fn process_capture_from(group: u32) -> u32;
    pub fn process_next_group() -> u32;
    pub fn process_find(cwd: *mut Node, name: *const c_char) -> *mut Node;
    pub fn process_program_help(name: *const c_char) -> *const c_char;
    pub fn process_list_jobs();
    pub fn process_foreground_job(job: u32) -> i32;
    pub fn process_kill_job(job: u32) -> i32;

    pub fn task_count() -> u32;
    pub fn task_kill(id: u32) -> i32;
    pub fn task_for_each(visit: extern "C" fn(task: *const TaskHead, context: *mut c_void), context: *mut c_void);
    pub fn task_state_name(state: u32) -> *const c_char;
    pub fn timer_ticks() -> u32;
    pub fn rtc_read(time: *mut RtcTime);
    pub fn rtc_weekday_name(weekday: u32) -> *const c_char;
    pub fn cpu_identify(info: *mut CpuInfo);
    pub fn cpu_feature_list(info: *const CpuInfo, out: *mut c_char, size: u32);
    pub fn heap_get_stats(stats: *mut HeapStats);
    pub fn pmm_total_bytes() -> u32;
    pub fn pmm_free_bytes() -> u32;
    pub fn mouse_present() -> i32;
    pub fn mouse_get(state: *mut MouseState);
    pub fn store_available() -> i32;
    pub fn store_sync() -> i32;
    pub fn store_get_info(info: *mut StoreInfo);

    pub static kernel_start: u8;
    pub static kernel_end: u8;
}

pub const TIMER_HZ: u32 = 100;
pub const MAX_COLUMNS: usize = 128;
pub const PIPE_SIZE: u32 = 2048;
pub const PROCESS_BAD_FILE: i32 = -999;
pub const PROCESS_NO_MEMORY: i32 = -998;
pub const PROCESS_TOO_MANY: i32 = -997;
pub const PROCESS_BAD_OUTPUT: i32 = -996;

pub unsafe fn inb(port: u16) -> u8 {
    let value: u8;
    core::arch::asm!("in al, dx", out("al") value, in("dx") port);
    value
}

pub unsafe fn outb(port: u16, value: u8) {
    core::arch::asm!("out dx, al", in("dx") port, in("al") value);
}

pub unsafe fn inw(port: u16) -> u16 {
    let value: u16;
    core::arch::asm!("in ax, dx", out("ax") value, in("dx") port);
    value
}

pub unsafe fn outw(port: u16, value: u16) {
    core::arch::asm!("out dx, ax", in("dx") port, in("ax") value);
}

/// The bytes of a C string, without its NUL.
pub unsafe fn cstr<'a>(p: *const c_char) -> &'a [u8] {
    if p.is_null() {
        return &[];
    }
    core::ffi::CStr::from_ptr(p).to_bytes()
}
