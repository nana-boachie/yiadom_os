//! The global descriptor table: the code and data segments for the kernel
//! (ring 0) and programs (ring 3), and the task state segment (src/gdt.h).
use core::mem::size_of;

pub const GDT_KERNEL_DATA: u32 = 0x10; // entry 2

/// One 8-byte segment descriptor. The base and limit are split into pieces
/// for compatibility with the 286, which had smaller fields.
#[repr(C, packed)]
#[derive(Clone, Copy)]
struct Entry {
    limit_low: u16,
    base_low: u16,
    base_middle: u8,
    access: u8,      // present, privilege ring, code or data, read/write
    granularity: u8, // limit bits 16-19, 4 KiB units, 32-bit mode
    base_high: u8,
}

/// The value lgdt reads: table size minus one, then its address.
#[repr(C, packed)]
struct Pointer {
    limit: u16,
    base: u32,
}

/// The task state segment. Only esp0/ss0 matter: the stack the CPU loads
/// when a ring 3 program is interrupted. An I/O map offset past the end
/// means programs may not touch any I/O port.
#[repr(C, packed)]
struct Tss {
    link: u32,
    esp0: u32,
    ss0: u32,
    unused: [u32; 22],
    trap: u16,
    io_map: u16,
}
const _: () = assert!(size_of::<Entry>() == 8 && size_of::<Pointer>() == 6 && size_of::<Tss>() == 104);

static mut GDT: [Entry; 6] = [entry(0, 0, 0, 0); 6];
static mut TSS: Tss = Tss { link: 0, esp0: 0, ss0: 0, unused: [0; 22], trap: 0, io_map: 0 };
static mut GDTR: Pointer = Pointer { limit: 0, base: 0 };

const fn entry(base: u32, limit: u32, access: u8, flags: u8) -> Entry {
    Entry {
        limit_low: limit as u16,
        base_low: base as u16,
        base_middle: (base >> 16) as u8,
        access,
        granularity: ((limit >> 16) & 0x0F) as u8 | (flags & 0xF0),
        base_high: (base >> 24) as u8,
    }
}

#[no_mangle]
pub unsafe extern "C" fn gdt_init() {
    let tss = &raw mut TSS;
    (*tss).ss0 = GDT_KERNEL_DATA;
    (*tss).io_map = size_of::<Tss>() as u16;
    // Flat memory: every segment starts at 0 and covers all 4 GiB.
    *(&raw mut GDT) = [
        entry(0, 0, 0, 0),             // the CPU requires a null entry
        entry(0, 0xFFFFF, 0x9A, 0xC0), // ring 0 code: execute/read
        entry(0, 0xFFFFF, 0x92, 0xC0), // ring 0 data: read/write
        entry(0, 0xFFFFF, 0xFA, 0xC0), // ring 3 code
        entry(0, 0xFFFFF, 0xF2, 0xC0), // ring 3 data
        entry(tss as u32, size_of::<Tss>() as u32 - 1, 0x89, 0x00), // available TSS
    ];
    *(&raw mut GDTR) = Pointer { limit: size_of::<[Entry; 6]>() as u16 - 1, base: &raw const GDT as u32 };

    // lgdt only records where the table is. Segment registers keep their old
    // cached values until reloaded, so a far jump reloads CS and moves reload
    // the data segment registers. DS, ES, FS and GS hold the ring 3 data
    // segment (the kernel may use it too), so they never need changing when
    // entering or leaving a program; SS must match the ring, so it stays
    // the kernel's.
    core::arch::asm!(
        "lgdt ({gdtr})",
        "ljmp $0x08, $2f",
        "2:",
        "mov $0x23, %ax",
        "mov %ax, %ds",
        "mov %ax, %es",
        "mov %ax, %fs",
        "mov %ax, %gs",
        "mov $0x10, %ax",
        "mov %ax, %ss",
        "mov $0x28, %ax",
        "ltr %ax",
        gdtr = in(reg) &raw const GDTR,
        out("eax") _,
        options(att_syntax),
    );
}

/// The stack the CPU switches to when an interrupt arrives in ring 3.
#[no_mangle]
pub unsafe extern "C" fn gdt_set_kernel_stack(top: u32) {
    (*(&raw mut TSS)).esp0 = top;
}

#[no_mangle]
pub extern "C" fn gdt_current_code_selector() -> u16 {
    let cs: u16;
    unsafe { core::arch::asm!("mov {0:x}, cs", out(reg) cs, options(nomem, nostack, preserves_flags)) };
    cs
}
