//! The Yiadom OS runtime for Rust programs: system calls, text output,
//! input, files and arguments. Each program includes it with `mod sys;`
//! and defines `fn main(args: Args) -> i32`.
//!
//! Programs run in ring 3 at 0x40000000 with their own memory. They reach
//! the kernel only through `int 0x80`: eax holds the call number, ebx, ecx
//! and edx the arguments, and the result comes back in eax.
//!
//! It avoids `core::fmt` on purpose: formatting machinery would add several
//! KiB to every program, and printing numbers by hand takes a few lines.

#![allow(dead_code)]

use core::arch::asm;

const EXIT: u32 = 0;
const WRITE: u32 = 1;
const READ_LINE: u32 = 2;
const GET_KEY: u32 = 3;
const SLEEP: u32 = 4;
const TIME: u32 = 5;
const GETPID: u32 = 6;
const SBRK: u32 = 7;
const READ_FILE: u32 = 8;
const WRITE_FILE: u32 = 9;
const APPEND_FILE: u32 = 10;
const SPAWN: u32 = 11;
const WAIT: u32 = 12;

#[inline(always)]
pub fn syscall(number: u32, a: u32, b: u32, c: u32) -> i32 {
    let result: i32;
    unsafe {
        asm!("int 0x80", inlateout("eax") number as i32 => result,
             in("ebx") a, in("ecx") b, in("edx") c, options(nostack));
    }
    result
}

pub fn exit(code: i32) -> ! {
    syscall(EXIT, code as u32, 0, 0);
    loop {}
}

pub fn print(text: &str) {
    print_bytes(text.as_bytes());
}

pub fn print_bytes(bytes: &[u8]) {
    syscall(WRITE, bytes.as_ptr() as u32, bytes.len() as u32, 0);
}

/// Writes `value` in decimal at the end of `space`; returns those bytes.
fn decimal(value: i64, space: &mut [u8; 20]) -> &[u8] {
    let mut i = space.len();
    let mut n = value.unsigned_abs();
    loop {
        i -= 1;
        space[i] = b'0' + (n % 10) as u8;
        n /= 10;
        if n == 0 {
            break;
        }
    }
    if value < 0 {
        i -= 1;
        space[i] = b'-';
    }
    &space[i..]
}

pub fn print_num(value: i64) {
    print_bytes(decimal(value, &mut [0; 20]));
}

/// Collects output and sends it in blocks: much faster than many small
/// prints when the output goes into a pipe. Sent when full and at drop.
pub struct Output {
    buffer: [u8; 512],
    length: usize,
}

impl Output {
    pub fn new() -> Self {
        Output { buffer: [0; 512], length: 0 }
    }

    pub fn str(&mut self, text: &str) {
        self.bytes(text.as_bytes());
    }

    pub fn bytes(&mut self, bytes: &[u8]) {
        if self.length + bytes.len() > self.buffer.len() {
            self.flush();
        }
        if bytes.len() > self.buffer.len() {
            print_bytes(bytes);
        } else {
            self.buffer[self.length..self.length + bytes.len()].copy_from_slice(bytes);
            self.length += bytes.len();
        }
    }

    pub fn num(&mut self, value: i64) {
        self.bytes(decimal(value, &mut [0; 20]));
    }

    pub fn line(&mut self, text: &str) {
        self.str(text);
        self.bytes(b"\n");
    }

    pub fn flush(&mut self) {
        print_bytes(&self.buffer[..self.length]);
        self.length = 0;
    }
}

impl Drop for Output {
    fn drop(&mut self) {
        self.flush();
    }
}

/// Reads one line of input without its newline: typed (shown as you type,
/// Backspace works), piped in with |, or from a file with <. None at the
/// end of the input; when typing, Ctrl+D on an empty line ends it.
pub fn read_line(buffer: &mut [u8]) -> Option<&str> {
    let n = syscall(READ_LINE, buffer.as_mut_ptr() as u32, buffer.len() as u32, 0);
    if n < 0 {
        return None;
    }
    // The kernel only passes printable ASCII and tabs, which is valid UTF-8.
    Some(unsafe { core::str::from_utf8_unchecked(&buffer[..n as usize]) })
}

/// Reads every line of input into memory, for programs that need to see
/// all of it (sort, tail). None if memory runs out.
pub fn read_all_lines() -> Option<&'static mut [&'static str]> {
    let mut line = [0u8; 512];
    let mut text: *const u8 = core::ptr::null();
    let mut size = 0;
    // Each line goes right after the last one: alloc hands out memory in order.
    while let Some(next) = read_line(&mut line) {
        let block = alloc(next.len() + 1)?;
        if text.is_null() {
            text = block.as_ptr();
        }
        block[..next.len()].copy_from_slice(next.as_bytes());
        block[next.len()] = b'\n';
        size += next.len() + 1;
    }
    if size == 0 {
        return Some(&mut []);
    }
    let all = unsafe { core::slice::from_raw_parts(text, size) };
    let count = all.iter().filter(|&&b| b == b'\n').count();
    let word = core::mem::size_of::<&str>();
    let raw = alloc(count * word + 4)?;
    let at = (raw.as_mut_ptr() as usize + 3) & !3; // a list needs 4-byte alignment
    let list = unsafe { core::slice::from_raw_parts_mut(at as *mut &'static str, count) };
    let mut start = 0;
    let mut i = 0;
    for (end, &b) in all.iter().enumerate() {
        if b == b'\n' {
            list[i] = unsafe { core::str::from_utf8_unchecked(&all[start..end]) };
            i += 1;
            start = end + 1;
        }
    }
    Some(list)
}

/// Finds `-n 5`-style options: the number after `flag`, if given.
pub fn option_num(args: &Args, flag: &str) -> Option<Option<i64>> {
    for i in 1..args.len() {
        if args.get(i) == flag {
            return Some(parse_int(args.get(i + 1)));
        }
    }
    None
}

/// True if `flag` (like "-v") is among the arguments.
pub fn has_flag(args: &Args, flag: &str) -> bool {
    (1..args.len()).any(|i| args.get(i) == flag)
}

/// Waits for one key press. Arrows and similar keys give codes 0x80 and up.
pub fn get_key() -> u8 {
    syscall(GET_KEY, 0, 0, 0) as u8
}

pub fn sleep(milliseconds: u32) {
    syscall(SLEEP, milliseconds, 0, 0);
}

/// Milliseconds since the system started.
pub fn time_ms() -> u32 {
    syscall(TIME, 0, 0, 0) as u32
}

pub fn pid() -> u32 {
    syscall(GETPID, 0, 0, 0) as u32
}

/// Grows the program's memory by `bytes` and returns the new block (zeroed),
/// or None if there is not enough memory.
pub fn alloc(bytes: usize) -> Option<&'static mut [u8]> {
    let start = syscall(SBRK, bytes as u32, 0, 0);
    if start == -1 {
        return None;
    }
    Some(unsafe { core::slice::from_raw_parts_mut(start as u32 as *mut u8, bytes) })
}

/// Paths go to the kernel NUL-terminated; this makes a terminated copy.
fn with_path<T>(path: &str, run: impl FnOnce(u32) -> T) -> Option<T> {
    let mut buffer = [0u8; 256];
    if path.len() >= buffer.len() {
        return None;
    }
    buffer[..path.len()].copy_from_slice(path.as_bytes());
    Some(run(buffer.as_ptr() as u32))
}

/// Reads a file (relative to the shell's folder) into `buffer`.
/// Returns the file's full size, which may be larger than the buffer.
pub fn read_file(path: &str, buffer: &mut [u8]) -> Option<usize> {
    let n = with_path(path, |p| syscall(READ_FILE, p, buffer.as_mut_ptr() as u32, buffer.len() as u32))?;
    if n < 0 { None } else { Some(n as usize) }
}

/// Replaces a file's contents, creating it if needed.
pub fn write_file(path: &str, data: &[u8]) -> bool {
    with_path(path, |p| syscall(WRITE_FILE, p, data.as_ptr() as u32, data.len() as u32)).map_or(false, |n| n >= 0)
}

pub fn append_file(path: &str, data: &[u8]) -> bool {
    with_path(path, |p| syscall(APPEND_FILE, p, data.as_ptr() as u32, data.len() as u32)).map_or(false, |n| n >= 0)
}

/// Starts another program, e.g. `spawn("primes 1000")`, from /bin or a
/// path. It runs alongside this one. Returns its process id.
pub fn spawn(command: &str) -> Option<u32> {
    let pid = syscall(SPAWN, command.as_ptr() as u32, command.len() as u32, 0);
    if pid < 0 { None } else { Some(pid as u32) }
}

/// Waits for a program this one started and returns its exit code
/// (negative if it crashed). Each child can be waited for once.
pub fn wait(pid: u32) -> i32 {
    syscall(WAIT, pid, 0, 0)
}

/// Parses an optionally negative decimal number.
pub fn parse_int(text: &str) -> Option<i64> {
    let text = text.trim();
    let (negative, digits) = match text.strip_prefix('-') {
        Some(rest) => (true, rest),
        None => (false, text),
    };
    if digits.is_empty() || digits.len() > 18 {
        return None;
    }
    let mut value: i64 = 0;
    for b in digits.bytes() {
        if !b.is_ascii_digit() {
            return None;
        }
        value = value * 10 + (b - b'0') as i64;
    }
    Some(if negative { -value } else { value })
}

/// The command line: args.get(0) is the program's name.
pub struct Args {
    count: usize,
    list: *const *const u8,
}

impl Args {
    pub fn len(&self) -> usize {
        self.count
    }

    pub fn get(&self, index: usize) -> &str {
        if index >= self.count {
            return "";
        }
        unsafe {
            let start = *self.list.add(index);
            let mut length = 0;
            while *start.add(length) != 0 {
                length += 1;
            }
            core::str::from_utf8_unchecked(core::slice::from_raw_parts(start, length))
        }
    }
}

/// The kernel starts a program here, with argc and argv on the stack as if
/// it had been called from C.
#[no_mangle]
pub extern "C" fn _start(argc: usize, argv: *const *const u8) -> ! {
    exit(crate::main(Args { count: argc, list: argv }))
}

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    print("\nThe program panicked.\n");
    exit(101)
}
