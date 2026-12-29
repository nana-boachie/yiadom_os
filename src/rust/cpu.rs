//! What the processor is and can do, from CPUID (src/cpu.h).
use core::arch::x86::{CpuidResult, __cpuid_count};
use core::ffi::c_char;

/// A C `struct cpu_info`.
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

#[allow(unused_unsafe)] // __cpuid_count is unsafe in older Rust versions
fn cpuid(leaf: u32) -> CpuidResult {
    unsafe { __cpuid_count(leaf, 0) }
}

/// CPUID exists if software can flip the ID bit (21) in EFLAGS.
fn has_cpuid() -> bool {
    let (before, after): (u32, u32);
    unsafe {
        core::arch::asm!(
            "pushfd",
            "pop {before}",
            "mov {after}, {before}",
            "xor {after}, 0x200000",
            "push {after}",
            "popfd",
            "pushfd",
            "pop {after}",
            "push {before}",
            "popfd",
            before = out(reg) before,
            after = out(reg) after,
        );
    }
    (before ^ after) & 0x200000 != 0
}

fn put(out: &mut [u8], words: &[u32]) {
    for (chunk, word) in out.chunks_mut(4).zip(words) {
        chunk.copy_from_slice(&word.to_le_bytes()[..chunk.len()]);
    }
}

#[no_mangle]
pub unsafe extern "C" fn cpu_identify(info: *mut CpuInfo) {
    let info = &mut *info;
    *info = CpuInfo { vendor: [0; 13], brand: [0; 49], family: 0, model: 0, stepping: 0,
                      features_edx: 0, features_ecx: 0, has_cpuid: 0 };
    if !has_cpuid() {
        info.vendor[..7].copy_from_slice(b"unknown");
        return;
    }
    info.has_cpuid = 1;

    let r = cpuid(0);
    put(&mut info.vendor[..12], &[r.ebx, r.edx, r.ecx]); // the vendor string is in ebx, edx, ecx

    if r.eax >= 1 {
        let r = cpuid(1);
        info.stepping = r.eax & 0xF;
        info.model = (r.eax >> 4) & 0xF;
        info.family = (r.eax >> 8) & 0xF;
        if info.family == 0xF {
            info.family += (r.eax >> 20) & 0xFF;
        }
        if info.family == 0x6 || info.family >= 0xF {
            info.model += ((r.eax >> 16) & 0xF) << 4;
        }
        info.features_ecx = r.ecx;
        info.features_edx = r.edx;
    }

    if cpuid(0x8000_0000).eax >= 0x8000_0004 {
        for i in 0..3 {
            let r = cpuid(0x8000_0002 + i);
            put(&mut info.brand[i as usize * 16..][..16], &[r.eax, r.ebx, r.ecx, r.edx]);
        }
        // Drop the leading spaces some processors pad the name with.
        let spaces = info.brand.iter().take_while(|&&b| b == b' ').count();
        info.brand.copy_within(spaces.., 0);
        info.brand[49 - spaces..].fill(0);
    }
}

/// Writes the names of supported features, separated by spaces.
#[no_mangle]
pub unsafe extern "C" fn cpu_feature_list(info: *const CpuInfo, out: *mut c_char, size: u32) {
    // (in ecx rather than edx, bit, name)
    const FEATURES: [(bool, u32, &[u8]); 22] = [
        (false, 0, b"fpu"), (false, 4, b"tsc"), (false, 5, b"msr"), (false, 6, b"pae"), (false, 8, b"cx8"),
        (false, 9, b"apic"), (false, 13, b"pge"), (false, 15, b"cmov"), (false, 23, b"mmx"),
        (false, 24, b"fxsr"), (false, 25, b"sse"), (false, 26, b"sse2"), (false, 28, b"htt"),
        (true, 0, b"sse3"), (true, 9, b"ssse3"), (true, 19, b"sse4.1"), (true, 20, b"sse4.2"),
        (true, 23, b"popcnt"), (true, 25, b"aes"), (true, 28, b"avx"), (true, 30, b"rdrand"),
        (true, 31, b"hypervisor"),
    ];
    let info = &*info;
    let out = core::slice::from_raw_parts_mut(out as *mut u8, size as usize);
    let mut at = 0;
    out[0] = 0;
    for (in_ecx, bit, name) in FEATURES {
        let register = if in_ecx { info.features_ecx } else { info.features_edx };
        if register & (1 << bit) == 0 {
            continue;
        }
        if at + name.len() + 2 > out.len() {
            break;
        }
        if at > 0 {
            out[at] = b' ';
            at += 1;
        }
        out[at..at + name.len()].copy_from_slice(name);
        at += name.len();
        out[at] = 0;
    }
}
