//! A 32-bit linear framebuffer on the Bochs/QEMU graphics adapter (BGA),
//! for the desktop. init first copies the 8 x 16 font out of the VGA card
//! (the one the BIOS loaded for text mode), so the kernel carries no font of
//! its own. Every drawing call clips to the screen.
use crate::c;
use core::ptr::{self, null_mut};

const BGA_INDEX: u16 = 0x1CE;
const BGA_DATA: u16 = 0x1CF;
const BGA_ID: u16 = 0;
const BGA_XRES: u16 = 1;
const BGA_YRES: u16 = 2;
const BGA_BPP: u16 = 3;
const BGA_ENABLE: u16 = 4;
const BGA_ENABLED: u16 = 0x01;
const BGA_LINEAR: u16 = 0x40;
const PAGE_WRITE: u32 = 2;

static mut FRAME: *mut u32 = null_mut();
static mut WIDTH: i32 = 0;
static mut HEIGHT: i32 = 0;
static mut FONT: [[u8; 16]; 256] = [[0; 16]; 256];

unsafe fn bga_write(index: u16, value: u16) {
    c::outw(BGA_INDEX, index);
    c::outw(BGA_DATA, value);
}

unsafe fn bga_read(index: u16) -> u16 {
    c::outw(BGA_INDEX, index);
    c::inw(BGA_DATA)
}

/// Where the adapter's memory is: BAR 0 of PCI device 1234:1111 on bus 0.
unsafe fn find_framebuffer() -> u32 {
    for device in 0..32 {
        if c::pci_read(device, 0) == 0x1111_1234 {
            return c::pci_read(device, 0x10) & 0xFFFF_FFF0;
        }
    }
    0
}

unsafe fn read_register(port: u16, index: u8) -> u8 {
    c::outb(port, index);
    c::inb(port + 1)
}

unsafe fn write_register(port: u16, index: u8, value: u8) {
    c::outb(port, index);
    c::outb(port + 1, value);
}

/// In text mode the VGA card keeps the font in memory plane 2, 32 bytes a
/// character. Point the read window at that plane, copy, put things back.
unsafe fn copy_vga_font() {
    let memory_mode = read_register(0x3C4, 4);
    let read_map = read_register(0x3CE, 4);
    let mode = read_register(0x3CE, 5);
    let misc = read_register(0x3CE, 6);
    write_register(0x3C4, 4, 0x06); // planes in sequence, not odd/even
    write_register(0x3CE, 4, 0x02); // read plane 2
    write_register(0x3CE, 5, 0x00);
    write_register(0x3CE, 6, 0x04); // the window at 0xA0000
    let plane = 0xA0000 as *const u8;
    for (character, glyph) in (*ptr::addr_of_mut!(FONT)).iter_mut().enumerate() {
        for (row, bits) in glyph.iter_mut().enumerate() {
            *bits = ptr::read_volatile(plane.add(character * 32 + row));
        }
    }
    write_register(0x3C4, 4, memory_mode);
    write_register(0x3CE, 4, read_map);
    write_register(0x3CE, 5, mode);
    write_register(0x3CE, 6, misc);
}

/// Graphics mode at width x height; false when there is no such adapter,
/// and the OS stays in text mode.
pub unsafe fn init(width: u32, height: u32) -> bool {
    let id = bga_read(BGA_ID);
    if !(0xB0C2..=0xB0CF).contains(&id) {
        return false; // 0xB0C2 and later do 32 bits a pixel
    }
    let base = find_framebuffer();
    if base == 0 {
        return false;
    }
    let mut offset = 0;
    while offset < width * height * 4 {
        if c::paging_map(base + offset, base + offset, PAGE_WRITE) == 0 {
            return false;
        }
        offset += c::PAGE_SIZE;
    }
    copy_vga_font();
    bga_write(BGA_ENABLE, 0);
    bga_write(BGA_XRES, width as u16);
    bga_write(BGA_YRES, height as u16);
    bga_write(BGA_BPP, 32);
    bga_write(BGA_ENABLE, BGA_ENABLED | BGA_LINEAR);
    if bga_read(BGA_XRES) as u32 != width || bga_read(BGA_YRES) as u32 != height {
        return false;
    }
    FRAME = base as *mut u32;
    WIDTH = width as i32;
    HEIGHT = height as i32;
    true
}

unsafe fn at(x: i32, y: i32) -> *mut u32 {
    FRAME.add((y * WIDTH + x) as usize)
}

pub unsafe fn fill(mut x: i32, mut y: i32, mut w: i32, mut h: i32, color: u32) {
    if x < 0 {
        w += x;
        x = 0;
    }
    if y < 0 {
        h += y;
        y = 0;
    }
    w = w.min(WIDTH - x);
    h = h.min(HEIGHT - y);
    if w <= 0 || h <= 0 {
        return;
    }
    for row in y..y + h {
        core::slice::from_raw_parts_mut(at(x, row), w as usize).fill(color);
    }
}

pub unsafe fn frame(x: i32, y: i32, w: i32, h: i32, t: i32, color: u32) {
    fill(x, y, w, t, color);
    fill(x, y + h - t, w, t, color);
    fill(x, y + t, t, h - 2 * t, color);
    fill(x + w - t, y + t, t, h - 2 * t, color);
}

pub unsafe fn glyph(x: i32, y: i32, character: u8, fg: u32, bg: u32) {
    if x < 0 || y < 0 || x + 8 > WIDTH || y + 16 > HEIGHT {
        return;
    }
    let mut p = at(x, y);
    for &bits in &(*ptr::addr_of!(FONT))[character as usize] {
        for i in 0..8 {
            *p.add(i) = if bits & (0x80 >> i) != 0 { fg } else { bg };
        }
        p = p.add(WIDTH as usize);
    }
}

pub unsafe fn text(x: i32, y: i32, text: &[u8], fg: u32, bg: u32) {
    for (i, &character) in text.iter().enumerate() {
        glyph(x + i as i32 * 8, y, character, fg, bg);
    }
}

/// Moves a rectangle's pixels up by `dy`, as text scrolls. The rectangle
/// must be on the screen (terminal tiles always are).
pub unsafe fn scroll_up(x: i32, y: i32, w: i32, h: i32, dy: i32) {
    if dy <= 0 || dy >= h {
        return;
    }
    for row in y..y + h - dy {
        ptr::copy_nonoverlapping(at(x, row + dy), at(x, row), w as usize);
    }
}

fn on_screen(x: i32, y: i32) -> bool {
    unsafe { x >= 0 && y >= 0 && x < WIDTH && y < HEIGHT }
}

pub unsafe fn get(x: i32, y: i32) -> u32 {
    if on_screen(x, y) { *at(x, y) } else { 0 }
}

pub unsafe fn put(x: i32, y: i32, color: u32) {
    if on_screen(x, y) {
        *at(x, y) = color;
    }
}
