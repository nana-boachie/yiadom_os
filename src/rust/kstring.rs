//! memset, memcpy, strcmp and friends (src/kstring.h). C code and the
//! compiler (for both languages) call these by their standard names.
//!
//! The compiler may turn a byte loop into a call to memset, memcpy or
//! strlen, which inside those very functions would call itself forever.
//! So the copies and fills are one `rep` instruction each, and the loops
//! that only read go through read_volatile, which the compiler leaves as
//! written.
use core::ffi::{c_char, c_void};
use core::ptr::read_volatile;

#[no_mangle]
pub unsafe extern "C" fn memset(dest: *mut c_void, value: i32, count: usize) -> *mut c_void {
    core::arch::asm!("rep stosb", inout("edi") dest => _, inout("ecx") count => _, in("al") value as u8,
                     options(nostack, preserves_flags));
    dest
}

#[no_mangle]
pub unsafe extern "C" fn memcpy(dest: *mut c_void, src: *const c_void, count: usize) -> *mut c_void {
    // LLVM keeps esi for itself, so it is swapped in and back out.
    core::arch::asm!("xchg esi, {src}", "rep movsb", "xchg esi, {src}",
                     src = inout(reg) src => _, inout("edi") dest => _, inout("ecx") count => _,
                     options(nostack, preserves_flags));
    dest
}

#[no_mangle]
pub unsafe extern "C" fn memmove(dest: *mut c_void, src: *const c_void, count: usize) -> *mut c_void {
    if (dest as usize) < (src as usize) || count == 0 {
        return memcpy(dest, src, count);
    }
    // Overlapping with dest after src: copy from the last byte backwards.
    core::arch::asm!("xchg esi, {src}", "std", "rep movsb", "cld", "xchg esi, {src}",
                     src = inout(reg) src.byte_add(count - 1) => _, inout("edi") dest.byte_add(count - 1) => _,
                     inout("ecx") count => _, options(nostack));
    dest
}

#[no_mangle]
pub unsafe extern "C" fn memcmp(a: *const c_void, b: *const c_void, count: usize) -> i32 {
    let (a, b) = (a as *const u8, b as *const u8);
    for i in 0..count {
        let (x, y) = (read_volatile(a.add(i)), read_volatile(b.add(i)));
        if x != y {
            return if x < y { -1 } else { 1 };
        }
    }
    0
}

/// Rust compares byte slices with bcmp: only "equal or not" matters.
#[no_mangle]
pub unsafe extern "C" fn bcmp(a: *const c_void, b: *const c_void, count: usize) -> i32 {
    memcmp(a, b, count)
}

#[no_mangle]
pub unsafe extern "C" fn strlen(text: *const c_char) -> usize {
    let mut n = 0;
    while read_volatile(text.add(n)) != 0 {
        n += 1;
    }
    n
}

#[no_mangle]
pub unsafe extern "C" fn strcmp(mut a: *const c_char, mut b: *const c_char) -> i32 {
    while *a != 0 && *a == *b {
        a = a.add(1);
        b = b.add(1);
    }
    *a as u8 as i32 - *b as u8 as i32
}

#[no_mangle]
pub unsafe extern "C" fn strncmp(a: *const c_char, b: *const c_char, count: usize) -> i32 {
    for i in 0..count {
        let (x, y) = (*a.add(i) as u8, *b.add(i) as u8);
        if x != y || x == 0 {
            return x as i32 - y as i32;
        }
    }
    0
}

/// Copies at most size - 1 bytes and always ends with a NUL.
#[no_mangle]
pub unsafe extern "C" fn strlcopy(dest: *mut c_char, src: *const c_char, size: usize) {
    if size == 0 {
        return;
    }
    let mut i = 0;
    while i + 1 < size && *src.add(i) != 0 {
        *dest.add(i) = *src.add(i);
        i += 1;
    }
    *dest.add(i) = 0;
}

/// Appends, always terminated.
#[no_mangle]
pub unsafe extern "C" fn strlcat(dest: *mut c_char, src: *const c_char, size: usize) {
    let length = strlen(dest);
    if length < size {
        strlcopy(dest.add(length), src, size - length);
    }
}

#[no_mangle]
pub unsafe extern "C" fn strchr(mut text: *const c_char, c: i32) -> *mut c_char {
    loop {
        if *text == c as c_char {
            return text as *mut c_char;
        }
        if *text == 0 {
            return core::ptr::null_mut();
        }
        text = text.add(1);
    }
}
