//! The kernel heap at 0xD0000000, grown one page at a time (src/heap.h).
//! Allocations are 16-byte aligned.
use crate::c::{panic, NoInterrupts};
use crate::paging::{paging_map, PAGE_WRITE};
use crate::pmm::{pmm_alloc, pmm_free, PAGE_SIZE};
use core::ffi::c_void;
use core::mem::size_of;
use core::ptr::null_mut;

const HEAP_START: u32 = 0xD000_0000;
const HEAP_LIMIT: u32 = 0xE000_0000;
const MAGIC: u32 = 0x59A0_B10C;
const HEADER: u32 = size_of::<Block>() as u32;

/// Blocks sit back to back in address order: a header, then the payload.
#[repr(C)]
struct Block {
    size: u32, // payload bytes
    free: u32,
    next: *mut Block,
    magic: u32,
}
const _: () = assert!(size_of::<Block>() == 16);

/// A C `struct heap_stats`.
#[repr(C)]
pub struct HeapStats {
    pub mapped_bytes: u32,
    pub used_bytes: u32,
    pub free_bytes: u32,
    pub blocks: u32,
}

struct Heap {
    first: *mut Block,
    brk: u32,    // end of the last block
    mapped: u32, // end of the mapped pages
}

static mut HEAP: Heap = Heap { first: null_mut(), brk: HEAP_START, mapped: HEAP_START };

unsafe fn state() -> &'static mut Heap {
    &mut *(&raw mut HEAP)
}

/// Grows the heap by `bytes`, mapping pages as needed.
unsafe fn extend(h: &mut Heap, bytes: u32) -> bool {
    if bytes > HEAP_LIMIT - h.brk {
        return false;
    }
    let wanted = h.brk + bytes;
    while h.mapped < wanted {
        let frame = pmm_alloc();
        if frame == 0 || paging_map(h.mapped, frame, PAGE_WRITE) == 0 {
            if frame != 0 {
                pmm_free(frame);
            }
            return false;
        }
        h.mapped += PAGE_SIZE;
    }
    h.brk = wanted;
    true
}

#[no_mangle]
pub unsafe extern "C" fn kmalloc(size: usize) -> *mut c_void {
    if size == 0 || size > (HEAP_LIMIT - HEAP_START) as usize {
        return null_mut();
    }
    let need = (size as u32 + 15) & !15;
    let _off = NoInterrupts::new();
    let h = state();

    let mut b = h.first;
    let mut last: *mut Block = null_mut();
    while !b.is_null() && !((*b).free != 0 && (*b).size >= need) {
        last = b;
        b = (*b).next;
    }

    if b.is_null() {
        if !last.is_null() && (*last).free != 0 {
            // Grow the free block at the end instead of adding another.
            if !extend(h, need - (*last).size) {
                return null_mut();
            }
            (*last).size = need;
            b = last;
        } else {
            if !extend(h, HEADER + need) {
                return null_mut();
            }
            b = (h.brk - HEADER - need) as *mut Block;
            b.write(Block { size: need, free: 0, next: null_mut(), magic: MAGIC });
            if last.is_null() {
                h.first = b;
            } else {
                (*last).next = b;
            }
        }
    }

    if (*b).size >= need + HEADER + 16 {
        // Split off what isn't needed as a free block of its own.
        let rest = (b.add(1) as *mut u8).add(need as usize) as *mut Block;
        rest.write(Block { size: (*b).size - need - HEADER, free: 1, next: (*b).next, magic: MAGIC });
        (*b).next = rest;
        (*b).size = need;
    }
    (*b).free = 0;
    b.add(1) as *mut c_void
}

#[no_mangle]
pub unsafe extern "C" fn kzalloc(size: usize) -> *mut c_void {
    let p = kmalloc(size);
    if !p.is_null() {
        core::ptr::write_bytes(p as *mut u8, 0, size);
    }
    p
}

#[no_mangle]
pub unsafe extern "C" fn kfree(pointer: *mut c_void) {
    if pointer.is_null() {
        return;
    }
    let b = (pointer as *mut Block).sub(1);
    if (*b).magic != MAGIC || (*b).free != 0 {
        panic(c"kfree: invalid or double free".as_ptr());
    }
    let _off = NoInterrupts::new();
    (*b).free = 1;
    // Merge neighbouring free blocks so space can be reused for larger
    // allocations.
    let mut x = state().first;
    while !x.is_null() {
        let next = (*x).next;
        if (*x).free != 0 && !next.is_null() && (*next).free != 0 {
            (*x).size += HEADER + (*next).size;
            (*x).next = (*next).next;
        } else {
            x = next;
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn heap_get_stats(stats: *mut HeapStats) {
    let _off = NoInterrupts::new();
    let h = state();
    let mut s = HeapStats { mapped_bytes: h.mapped - HEAP_START, used_bytes: 0, free_bytes: 0, blocks: 0 };
    let mut b = h.first;
    while !b.is_null() {
        s.blocks += 1;
        if (*b).free != 0 {
            s.free_bytes += (*b).size;
        } else {
            s.used_bytes += (*b).size;
        }
        b = (*b).next;
    }
    *stats = s;
}
