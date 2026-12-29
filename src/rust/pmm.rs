//! The physical memory manager: hands out 4 KiB frames of RAM, tracked in a
//! bitmap (src/pmm.h).
use crate::c::NoInterrupts;

pub const PAGE_SIZE: u32 = 4096;

/// Only RAM below 1 GiB is used: the kernel maps it 1:1 there, and the space
/// above belongs to programs (1-3 GiB) and the kernel heap.
const MAX_FRAMES: u32 = 0x40000;

const MULTIBOOT_INFO_MEMORY: u32 = 1 << 0;
const MULTIBOOT_INFO_MEMORY_MAP: u32 = 1 << 6;
const MULTIBOOT_MEMORY_AVAILABLE: u32 = 1;

/// The start of a C `struct multiboot_info`: the structure the bootloader
/// leaves in memory. Only these fields matter here.
#[repr(C, packed)]
#[allow(dead_code)] // the fields before mmap_addr fix where it is
pub struct MultibootInfo {
    flags: u32,
    mem_lower: u32, // KiB below 1 MiB
    mem_upper: u32, // KiB above 1 MiB
    boot_device: u32,
    cmdline: u32,
    mods_count: u32,
    mods_addr: u32,
    syms: [u32; 4],
    mmap_length: u32,
    mmap_addr: u32,
}

/// A C `struct multiboot_mmap_entry`. `size` excludes itself, so the next
/// entry is at entry + size + 4.
#[repr(C, packed)]
struct MmapEntry {
    size: u32,
    addr: u64,
    len: u64,
    kind: u32,
}

extern "C" {
    static kernel_end: u8;
}

struct Pmm {
    /// 1 bit per frame, 1 = in use. Placed just after the kernel and sized
    /// for the RAM actually present: 1 KiB covers 32 MiB.
    bitmap: *mut u32,
    free_frames: u32,
    usable_frames: u32,
    top_frame: u32,
    next_hint: u32,
    top_limit: u32,
}

static mut PMM: Pmm =
    Pmm { bitmap: core::ptr::null_mut(), free_frames: 0, usable_frames: 0, top_frame: 0, next_hint: 0, top_limit: 0 };

/// The allocator's state; callers keep interrupts off while they change it.
unsafe fn state() -> &'static mut Pmm {
    &mut *(&raw mut PMM)
}

impl Pmm {
    unsafe fn is_used(&self, frame: u32) -> bool {
        *self.bitmap.add((frame / 32) as usize) >> (frame % 32) & 1 != 0
    }

    unsafe fn set_used(&mut self, frame: u32) {
        *self.bitmap.add((frame / 32) as usize) |= 1 << (frame % 32);
    }

    unsafe fn set_free(&mut self, frame: u32) {
        *self.bitmap.add((frame / 32) as usize) &= !(1 << (frame % 32));
    }

    unsafe fn release_range(&mut self, address: u64, length: u64) {
        let first = (address + PAGE_SIZE as u64 - 1) >> 12; // whole frames only
        let end = ((address + length) >> 12).min(self.top_limit as u64);
        for frame in first as u32..end as u32 {
            if self.is_used(frame) {
                self.set_free(frame);
                self.free_frames += 1;
                self.usable_frames += 1;
            }
            self.top_frame = self.top_frame.max(frame + 1);
        }
    }
}

/// Calls `visit` with the address and length of each block of usable RAM
/// the bootloader reported.
unsafe fn for_each_available(info: &MultibootInfo, mut visit: impl FnMut(u64, u64)) {
    if info.flags & MULTIBOOT_INFO_MEMORY_MAP != 0 {
        let mut entry = info.mmap_addr;
        let end = info.mmap_addr + info.mmap_length;
        while entry < end {
            let e = (entry as *const MmapEntry).read_unaligned();
            if e.kind == MULTIBOOT_MEMORY_AVAILABLE {
                visit(e.addr, e.len);
            }
            entry += e.size + 4;
        }
    } else if info.flags & MULTIBOOT_INFO_MEMORY != 0 {
        visit(0x10_0000, info.mem_upper as u64 * 1024);
    }
}

#[no_mangle]
pub unsafe extern "C" fn pmm_init(info: *const MultibootInfo) {
    let info = &*info;
    let mut top = 0u64;
    for_each_available(info, |address, length| top = top.max(address + length));
    let frames = (top >> 12).min(MAX_FRAMES as u64) as u32;

    let s = state();
    let bitmap_bytes = frames.div_ceil(32) * 4;
    s.bitmap = ((&raw const kernel_end as u32 + PAGE_SIZE - 1) & !(PAGE_SIZE - 1)) as *mut u32;
    core::ptr::write_bytes(s.bitmap as *mut u8, 0xFF, bitmap_bytes as usize);
    s.top_limit = frames;
    for_each_available(info, |address, length| s.release_range(address, length));

    // Keep the first 1 MiB (BIOS data, VGA memory, the Multiboot info),
    // the kernel image and the bitmap itself.
    let kernel_frames = (s.bitmap as u32 + bitmap_bytes).div_ceil(PAGE_SIZE);
    for frame in 0..kernel_frames.min(frames) {
        if !s.is_used(frame) {
            s.set_used(frame);
            s.free_frames -= 1;
        }
    }
    s.next_hint = kernel_frames;
}

/// A free 4 KiB frame of RAM (its physical address, which is also its
/// address in the kernel: RAM is mapped 1:1), or 0 when memory is full.
#[no_mangle]
pub unsafe extern "C" fn pmm_alloc() -> u32 {
    let _off = NoInterrupts::new();
    let s = state();
    let words = s.top_frame.div_ceil(32);
    for start in [s.next_hint / 32, 0] {
        for w in start..words {
            if *s.bitmap.add(w as usize) == u32::MAX {
                continue;
            }
            for bit in 0..32 {
                let frame = w * 32 + bit;
                if frame < s.top_frame && !s.is_used(frame) {
                    s.set_used(frame);
                    s.free_frames -= 1;
                    s.next_hint = frame + 1;
                    return frame * PAGE_SIZE;
                }
            }
        }
    }
    0
}

#[no_mangle]
pub unsafe extern "C" fn pmm_free(address: u32) {
    let frame = address / PAGE_SIZE;
    let _off = NoInterrupts::new();
    let s = state();
    if frame < s.top_frame && s.is_used(frame) {
        s.set_free(frame);
        s.free_frames += 1;
        s.next_hint = s.next_hint.min(frame);
    }
}

#[no_mangle]
pub unsafe extern "C" fn pmm_free_bytes() -> u32 {
    state().free_frames * PAGE_SIZE
}

#[no_mangle]
pub unsafe extern "C" fn pmm_total_bytes() -> u32 {
    state().usable_frames * PAGE_SIZE
}

/// The end of the highest usable frame.
#[no_mangle]
pub unsafe extern "C" fn pmm_top_address() -> u32 {
    state().top_frame * PAGE_SIZE
}
