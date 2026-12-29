//! Page tables (src/paging.h). The kernel maps RAM 1:1 below USER_BASE
//! and its heap above USER_TOP; each program gets a directory of its own
//! that shares those kernel parts.
use crate::c::{panic, NoInterrupts};
use crate::pmm::{pmm_alloc, pmm_free, pmm_top_address, PAGE_SIZE};
use core::ptr::{null_mut, write_bytes};

pub const PAGE_PRESENT: u32 = 1;
pub const PAGE_WRITE: u32 = 2;
pub const PAGE_USER: u32 = 4;
pub const USER_BASE: u32 = 0x4000_0000;
pub const USER_TOP: u32 = 0xC000_0000;

const IDENTITY_LIMIT: u32 = USER_BASE;
const FOUR_MIB: u32 = 0x40_0000;
const MAX_DIRECTORIES: usize = 8;
const ADDRESS: u32 = !0xFFF; // the frame address in a directory or table entry

struct Paging {
    kernel: *mut u32,                             // the kernel's directory
    loaded: *mut u32,                             // the directory now in CR3
    directories: [*mut u32; MAX_DIRECTORIES],     // live program directories
}

static mut PAGING: Paging = Paging { kernel: null_mut(), loaded: null_mut(), directories: [null_mut(); MAX_DIRECTORIES] };

unsafe fn state() -> &'static mut Paging {
    &mut *(&raw mut PAGING)
}

/// Finds (or with `create`, adds) the page table for an address; null if
/// there is none.
unsafe fn table_for(dir: *mut u32, virtual_address: u32, create: bool, flags: u32) -> *mut u32 {
    let index = (virtual_address >> 22) as usize;
    let entry = dir.add(index);
    if *entry & PAGE_PRESENT == 0 {
        if !create {
            return null_mut();
        }
        let table = pmm_alloc();
        if table == 0 {
            return null_mut();
        }
        write_bytes(table as *mut u8, 0, PAGE_SIZE as usize); // page tables are identity-mapped
        *entry = table | PAGE_PRESENT | PAGE_WRITE | flags;
        // A new kernel table: every program directory must see it too,
        // since interrupts run on kernel stacks that may live there.
        let s = state();
        if dir == s.kernel {
            for &d in s.directories.iter().filter(|d| !d.is_null()) {
                *d.add(index) = *entry;
            }
        }
    }
    (*entry & ADDRESS) as *mut u32
}

fn entry_index(virtual_address: u32) -> usize {
    ((virtual_address >> 12) & 0x3FF) as usize
}

/// Maps one page in the kernel's directory, which every program shares above
/// USER_TOP. Returns 0 if a page table could not be allocated.
#[no_mangle]
pub unsafe extern "C" fn paging_map(virtual_address: u32, physical_address: u32, flags: u32) -> i32 {
    let _off = NoInterrupts::new();
    let table = table_for(state().kernel, virtual_address, true, 0);
    if table.is_null() {
        return 0;
    }
    *table.add(entry_index(virtual_address)) = (physical_address & ADDRESS) | flags | PAGE_PRESENT;
    core::arch::asm!("invlpg [{}]", in(reg) virtual_address, options(nostack, preserves_flags));
    1
}

/// A new program directory sharing the kernel's tables; null if out of
/// memory or slots.
#[no_mangle]
pub unsafe extern "C" fn paging_new_directory() -> *mut u32 {
    let _off = NoInterrupts::new();
    let s = state();
    let Some(slot) = s.directories.iter_mut().find(|d| d.is_null()) else { return null_mut() };
    let dir = pmm_alloc() as *mut u32;
    if !dir.is_null() {
        core::ptr::copy_nonoverlapping(s.kernel, dir, 1024); // share the kernel's tables
        *slot = dir;
    }
    dir
}

/// Frees a program directory and every user page in it.
#[no_mangle]
pub unsafe extern "C" fn paging_free_directory(dir: *mut u32) {
    for i in (USER_BASE >> 22)..(USER_TOP >> 22) {
        let entry = *dir.add(i as usize);
        if entry & PAGE_PRESENT == 0 {
            continue;
        }
        let table = (entry & ADDRESS) as *mut u32;
        for j in 0..1024 {
            let page = *table.add(j);
            if page & PAGE_PRESENT != 0 {
                pmm_free(page & ADDRESS);
            }
        }
        pmm_free(table as u32);
    }
    {
        let _off = NoInterrupts::new();
        for d in state().directories.iter_mut().filter(|d| **d == dir) {
            *d = null_mut();
        }
    }
    pmm_free(dir as u32);
}

/// Maps a fresh zeroed page for a program. Returns 0 when out of memory.
#[no_mangle]
pub unsafe extern "C" fn paging_map_user(dir: *mut u32, virtual_address: u32, writable: i32) -> i32 {
    let table = table_for(dir, virtual_address, true, PAGE_USER);
    let frame = if table.is_null() { 0 } else { pmm_alloc() };
    if frame == 0 {
        return 0;
    }
    write_bytes(frame as *mut u8, 0, PAGE_SIZE as usize);
    *table.add(entry_index(virtual_address)) =
        frame | PAGE_PRESENT | PAGE_USER | if writable != 0 { PAGE_WRITE } else { 0 };
    1
}

/// The physical address a virtual address maps to, or 0 if unmapped.
#[no_mangle]
pub unsafe extern "C" fn paging_physical(dir: *mut u32, virtual_address: u32) -> u32 {
    let table = table_for(dir, virtual_address, false, 0);
    let entry = if table.is_null() { 0 } else { *table.add(entry_index(virtual_address)) };
    if entry & PAGE_PRESENT != 0 { (entry & ADDRESS) | (virtual_address & 0xFFF) } else { 0 }
}

/// Loads a directory into CR3; null means the kernel's.
#[no_mangle]
pub unsafe extern "C" fn paging_switch(dir: *mut u32) {
    let s = state();
    let dir = if dir.is_null() { s.kernel } else { dir };
    if dir != s.loaded {
        s.loaded = dir;
        core::arch::asm!("mov cr3, {}", in(reg) dir, options(nostack, preserves_flags));
    }
}

/// Identity-maps all usable RAM (virtual address = physical address) except
/// page 0, so null pointer accesses fault, then turns paging on.
#[no_mangle]
pub unsafe extern "C" fn paging_init() {
    let kernel = pmm_alloc() as *mut u32;
    if kernel.is_null() {
        panic(c"paging: no memory for the page directory".as_ptr());
    }
    write_bytes(kernel, 0, 1024);
    state().kernel = kernel;

    let limit = pmm_top_address().min(IDENTITY_LIMIT).next_multiple_of(FOUR_MIB);
    // Start at 4 KiB: page 0 stays unmapped to catch null pointers.
    for address in (PAGE_SIZE..limit).step_by(PAGE_SIZE as usize) {
        if paging_map(address, address, PAGE_WRITE) == 0 {
            panic(c"paging: out of memory while mapping RAM".as_ptr());
        }
    }

    paging_switch(null_mut());
    // PG: paging, WP: honour read-only pages.
    core::arch::asm!("mov {0}, cr0", "or {0}, 0x80010000", "mov cr0, {0}", out(reg) _, options(nostack));
}
