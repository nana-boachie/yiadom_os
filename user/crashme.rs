//! crashme [how]: crashes on purpose. The kernel stops just this program
//! and keeps running, which shows the memory protection at work.
#![no_std]
#![no_main]

mod sys;
use core::arch::asm;
use sys::*;

fn main(args: Args) -> i32 {
    let how = if args.len() > 1 { args.get(1) } else { "" };
    match how {
        "null" => unsafe {
            print("Reading address 0...\n");
            core::ptr::read_volatile(0 as *const u32);
        },
        "kernel" => unsafe {
            print("Writing over the kernel at 0x00100000...\n");
            core::ptr::write_volatile(0x0010_0000 as *mut u32, 0);
        },
        "port" => unsafe {
            print("Talking to the keyboard controller directly...\n");
            asm!("out dx, al", in("dx") 0x64u16, in("al") 0xFEu8);
        },
        "halt" => unsafe {
            print("Trying to halt the CPU...\n");
            asm!("cli", "hlt");
        },
        "divide" => unsafe {
            print("Dividing by zero...\n");
            asm!("div {0}", in(reg) 0u32, inout("eax") 1u32 => _, inout("edx") 0u32 => _);
        },
        "stack" => {
            print("Recursing until the stack runs out...\n");
            recurse(0);
        }
        "pointer" => {
            print("Asking the kernel to print from an unmapped address...\n");
            syscall(1, 0x8000_0000, 16, 0);
        }
        _ => {
            print("usage: crashme null|kernel|port|halt|divide|stack|pointer\n");
            return 2;
        }
    }
    print("Still alive?! That should have been stopped.\n");
    1
}

#[inline(never)]
#[allow(unconditional_recursion)]
fn recurse(depth: u32) -> u32 {
    let mut buffer = [0u8; 512];
    unsafe { core::ptr::write_volatile(&mut buffer[0], depth as u8) };
    // Reading the buffer back after the call keeps the compiler from
    // turning this into a loop: every level needs its own stack frame.
    recurse(depth + 1) + unsafe { core::ptr::read_volatile(&buffer[1]) } as u32
}
