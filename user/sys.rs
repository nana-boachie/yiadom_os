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
const OPEN: u32 = 13;
const CLOSE: u32 = 14;
const READ: u32 = 15;
const WRITE_TO: u32 = 16;
const SEEK: u32 = 17;
const STAT: u32 = 18;
const READ_DIR: u32 = 19;
const MAKE_DIR: u32 = 20;
const REMOVE: u32 = 21;
const RENAME: u32 = 22;
const COLOR: u32 = 23;
const DATE: u32 = 24;
const CHANGE_DIR: u32 = 25;
const CURRENT_DIR: u32 = 26;
const MOUSE: u32 = 27;
const WINDOW_OPEN: u32 = 28;
const WINDOW_DRAW: u32 = 29;
const WINDOW_EVENT: u32 = 30;
const WINDOW_CLOSE: u32 = 31;
const NET_INFO: u32 = 32;
const RESOLVE: u32 = 33;
const PING: u32 = 34;
const TCP_CONNECT: u32 = 35;
const TCP_SEND: u32 = 36;
const TCP_RECEIVE: u32 = 37;
const TCP_CLOSE: u32 = 38;
const AI_LEARN: u32 = 39;
const AI_SAY: u32 = 40;
const AI_STATS: u32 = 41;
const AI_FORGET: u32 = 42;
const SCREEN: u32 = 43;
const TERMINAL: u32 = 44;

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

    /// `text`, then spaces up to `width` characters.
    pub fn str_left(&mut self, text: &str, width: usize) {
        self.str(text);
        for _ in text.len()..width {
            self.bytes(b" ");
        }
    }

    /// `value`, with spaces in front up to `width` characters.
    pub fn num_right(&mut self, value: i64, width: usize) {
        let mut space = [0; 20];
        let digits = decimal(value, &mut space);
        for _ in digits.len()..width {
            self.bytes(b" ");
        }
        self.bytes(digits);
    }

    /// Changes the color for what follows (on the screen only).
    pub fn color(&mut self, color: u8) {
        self.flush();
        set_color(color);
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

/// Starts a program that runs on its own: nobody waits for it, it keeps
/// running after this one ends, and Ctrl+C here does not stop it.
pub fn spawn_detached(command: &str) -> Option<u32> {
    let pid = syscall(SPAWN, command.as_ptr() as u32, command.len() as u32, 1);
    if pid < 0 { None } else { Some(pid as u32) }
}

/// Opens a new terminal on the desktop whose shell runs `command` (false:
/// no desktop, or no room for another terminal).
pub fn open_terminal(command: &str) -> bool {
    syscall(TERMINAL, command.as_ptr() as u32, command.len() as u32, 0) == 0
}

/// Waits for a program this one started and returns its exit code
/// (negative if it crashed). Each child can be waited for once.
pub fn wait(pid: u32) -> i32 {
    syscall(WAIT, pid, 0, 0)
}

// ---- files by handle -------------------------------------------------------

/// Flags for File::open; combine them with |.
pub const READ_ONLY: u32 = 1;
pub const WRITE_ONLY: u32 = 2;
pub const CREATE: u32 = 4;
pub const TRUNCATE: u32 = 8;
pub const APPEND: u32 = 16;

/// Handles 0, 1 and 2 are always open: input, output and errors.
pub const INPUT: u32 = 0;
pub const ERRORS: u32 = 2;

/// Why a file call failed (the kernel's fs_result code).
pub type Error = i32;

/// The message for an error code, the same wording the kernel uses.
pub fn error_text(code: Error) -> &'static str {
    const MESSAGES: [&str; 12] = [
        "ok", "no such file or folder", "already exists", "not a folder", "is a folder",
        "folder is not empty", "invalid name", "out of memory", "in use as the current folder",
        "cannot move a folder into itself", "open in a program", "too many open files",
    ];
    MESSAGES.get(code.unsigned_abs() as usize).copied().unwrap_or("failed")
}

/// Prints "program: what: why" to the screen (handle 2, even in a pipe).
pub fn fail(program: &str, what: &str, code: Error) {
    for part in [program, ": ", what, ": ", error_text(code), "\n"] {
        eprint(part);
    }
}

pub fn eprint(text: &str) {
    syscall(WRITE_TO, ERRORS, text.as_ptr() as u32, text.len() as u32);
}

/// Text color when printing to the screen (ignored in pipes and files):
/// background * 16 + foreground, e.g. 0x0B for light cyan on black.
pub fn set_color(color: u8) {
    syscall(COLOR, color as u32, 0, 0);
}

/// Reads raw bytes of input (handle 0): piped in, from < file, or typed (a
/// whole line at a time, with its newline). 0 at the end (Ctrl+D).
pub fn read_input(buffer: &mut [u8]) -> usize {
    let n = syscall(READ, INPUT, buffer.as_mut_ptr() as u32, buffer.len() as u32);
    if n < 0 { 0 } else { n as usize }
}

fn result(n: i32) -> Result<u32, Error> {
    if n < 0 { Err(-n) } else { Ok(n as u32) }
}

/// What stat and File::next_entry report.
#[repr(C)]
pub struct Entry {
    pub size: u32,
    is_dir: u32,
    name: [u8; 32],
}

impl Entry {
    pub fn new() -> Self {
        Entry { size: 0, is_dir: 0, name: [0; 32] }
    }

    pub fn is_dir(&self) -> bool {
        self.is_dir != 0
    }

    pub fn name(&self) -> &str {
        let length = self.name.iter().position(|&b| b == 0).unwrap_or(self.name.len());
        unsafe { core::str::from_utf8_unchecked(&self.name[..length]) }
    }
}

/// An open file or folder; closed when dropped.
pub struct File(u32);

impl File {
    /// Opens `path` (relative to the program's folder) with READ_ONLY,
    /// WRITE_ONLY, CREATE, TRUNCATE and APPEND flags.
    pub fn open(path: &str, flags: u32) -> Result<File, Error> {
        let n = with_path(path, |p| syscall(OPEN, p, flags, 0)).unwrap_or(-6);
        result(n).map(File)
    }

    /// Reads up to buffer.len() bytes; 0 at the end of the file.
    pub fn read(&self, buffer: &mut [u8]) -> Result<usize, Error> {
        result(syscall(READ, self.0, buffer.as_mut_ptr() as u32, buffer.len() as u32)).map(|n| n as usize)
    }

    pub fn write(&self, data: &[u8]) -> Result<usize, Error> {
        result(syscall(WRITE_TO, self.0, data.as_ptr() as u32, data.len() as u32)).map(|n| n as usize)
    }

    /// Moves the position: from 0 = the start, 1 = here, 2 = the end.
    pub fn seek(&self, offset: i32, from: u32) -> Result<u32, Error> {
        result(syscall(SEEK, self.0, offset as u32, from))
    }

    /// For a folder: fills in the next entry; false after the last one.
    pub fn next_entry(&self, entry: &mut Entry) -> bool {
        syscall(READ_DIR, self.0, entry as *mut Entry as u32, 0) > 0
    }
}

impl Drop for File {
    fn drop(&mut self) {
        syscall(CLOSE, self.0, 0, 0);
    }
}

/// Size and kind of a file or folder.
pub fn stat(path: &str) -> Result<Entry, Error> {
    let mut entry = Entry::new();
    let n = with_path(path, |p| syscall(STAT, p, &mut entry as *mut Entry as u32, 0)).unwrap_or(-6);
    result(n).map(|_| entry)
}

pub fn make_dir(path: &str) -> Result<(), Error> {
    result(with_path(path, |p| syscall(MAKE_DIR, p, 0, 0)).unwrap_or(-6)).map(|_| ())
}

/// Removes a file, or a folder (with everything in it if `recursive`).
pub fn remove(path: &str, recursive: bool) -> Result<(), Error> {
    result(with_path(path, |p| syscall(REMOVE, p, recursive as u32, 0)).unwrap_or(-6)).map(|_| ())
}

/// Moves or renames; into `to` if it is a folder.
pub fn rename(from: &str, to: &str) -> Result<(), Error> {
    let n = with_path(from, |f| with_path(to, |t| syscall(RENAME, f, t, 0)).unwrap_or(-6)).unwrap_or(-6);
    result(n).map(|_| ())
}

/// "dir/name" in `space` (just `name` if dir is "" or name is absolute).
pub fn join_path<'a>(dir: &str, name: &str, space: &'a mut [u8; 256]) -> &'a str {
    let mut length = 0;
    let mut add = |part: &str, length: &mut usize| {
        let n = part.len().min(space.len() - *length);
        space[*length..*length + n].copy_from_slice(&part.as_bytes()[..n]);
        *length += n;
    };
    if !dir.is_empty() && !name.starts_with('/') {
        add(dir, &mut length);
        if !dir.ends_with('/') {
            add("/", &mut length);
        }
    }
    add(name, &mut length);
    unsafe { core::str::from_utf8_unchecked(&space[..length]) }
}

/// The last part of a path: "a/b/c.txt" gives "c.txt".
pub fn base_name(path: &str) -> &str {
    let path = path.trim_end_matches('/');
    path.rsplit('/').next().unwrap_or(path)
}

/// Prints arguments from `first` on, separated by spaces.
pub fn print_args(out: &mut Output, args: &Args, first: usize) {
    for i in first..args.len() {
        if i > first {
            out.str(" ");
        }
        out.str(args.get(i));
    }
}

/// The date and time from the real-time clock (UTC in QEMU).
#[repr(C)]
#[derive(Default)]
pub struct Date {
    pub year: u32,
    pub month: u32,
    pub day: u32,
    pub hour: u32,
    pub minute: u32,
    pub second: u32,
    pub weekday: u32, // 0 = Sunday
}

pub fn date() -> Date {
    let mut now = Date::default();
    syscall(DATE, &mut now as *mut Date as u32, 0, 0);
    now
}

/// Changes this program's folder (the shell's stays where it is).
pub fn change_dir(path: &str) -> Result<(), Error> {
    result(with_path(path, |p| syscall(CHANGE_DIR, p, 0, 0)).unwrap_or(-6)).map(|_| ())
}

/// This program's folder, as an absolute path.
pub fn current_dir(space: &mut [u8; 256]) -> &str {
    let n = syscall(CURRENT_DIR, space.as_mut_ptr() as u32, space.len() as u32, 0);
    let n = (n.max(0) as usize).min(space.len() - 1);
    unsafe { core::str::from_utf8_unchecked(&space[..n]) }
}

/// The mouse: position (0-639, 0-399 on the text screen), buttons (1 left,
/// 2 right, 4 middle) and a count that changes with every movement.
#[repr(C)]
#[derive(Default, Clone, Copy)]
pub struct Mouse {
    pub x: i32,
    pub y: i32,
    pub buttons: u32,
    pub events: u32,
}

/// The mouse now, or None without one.
pub fn mouse() -> Option<Mouse> {
    let mut m = Mouse::default();
    (syscall(MOUSE, 0, 0, &mut m as *mut Mouse as u32) == 0).then_some(m)
}

/// Waits until the mouse differs from `last` (by its events count).
pub fn mouse_wait(last: &Mouse) -> Option<Mouse> {
    let mut m = Mouse::default();
    (syscall(MOUSE, last.events, 1, &mut m as *mut Mouse as u32) == 0).then_some(m)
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

// ---- windows on the desktop ------------------------------------------------

pub const KEY_UP: u16 = 0x80;
pub const KEY_DOWN: u16 = 0x81;
pub const KEY_LEFT: u16 = 0x82;
pub const KEY_RIGHT: u16 = 0x83;
pub const KEY_HOME: u16 = 0x84;
pub const KEY_END: u16 = 0x85;
pub const KEY_DELETE: u16 = 0x86;
pub const KEY_PAGE_UP: u16 = 0x87;
pub const KEY_PAGE_DOWN: u16 = 0x88;

/// What happened in a window.
#[derive(Clone, Copy, PartialEq)]
pub enum Event {
    /// Draw everything again: the window is new, moved or resized (width, height).
    Redraw(i32, i32),
    Key(u16),
    MouseDown(i32, i32, u32),
    MouseUp(i32, i32, u32),
    /// The pointer moved; buttons held (1 left, 2 right, 4 middle).
    MouseMove(i32, i32, u32),
    /// Alt+Q: save if you like, then return. Programs that don't are stopped after 3 s.
    Close,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct Draw {
    op: u32,
    x: i32,
    y: i32,
    w: i32,
    h: i32,
    color: u32,
    background: u32,
    text: u32,
    length: u32,
}

#[repr(C)]
struct RawEvent {
    kind: u16,
    key: u16,
    x: i16,
    y: i16,
    buttons: u32,
}

const BATCH: usize = 64;

/// A tile on the desktop that this program draws in with 0xRRGGBB colours.
/// Drawing is collected and sent to the kernel in batches.
pub struct Window {
    queue: [Draw; BATCH],
    queued: usize,
}

impl Window {
    /// None when there is no desktop (text mode) or all 8 tiles are in use.
    pub fn open() -> Option<Window> {
        if syscall(WINDOW_OPEN, 0, 0, 0) < 0 {
            return None;
        }
        let empty = Draw { op: 0, x: 0, y: 0, w: 0, h: 0, color: 0, background: 0, text: 0, length: 0 };
        Some(Window { queue: [empty; BATCH], queued: 0 })
    }

    fn push(&mut self, draw: Draw) {
        if self.queued == BATCH {
            self.flush();
        }
        self.queue[self.queued] = draw;
        self.queued += 1;
    }

    pub fn fill(&mut self, x: i32, y: i32, w: i32, h: i32, color: u32) {
        self.push(Draw { op: 1, x, y, w, h, color, background: 0, text: 0, length: 0 });
    }

    pub fn line(&mut self, x0: i32, y0: i32, x1: i32, y1: i32, color: u32) {
        self.push(Draw { op: 2, x: x0, y: y0, w: x1, h: y1, color, background: 0, text: 0, length: 0 });
    }

    /// Text in the 8 x 16 font; (x, y) is the top left of the first letter.
    pub fn text(&mut self, x: i32, y: i32, text: &str, color: u32, background: u32) {
        let length = text.len() as u32;
        self.push(Draw { op: 3, x, y, w: 0, h: 0, color, background, text: text.as_ptr() as u32, length });
        self.flush(); // `text` may not live until a later flush
    }

    /// Sends what has been drawn so far to the screen.
    pub fn flush(&mut self) {
        if self.queued > 0 {
            syscall(WINDOW_DRAW, self.queue.as_ptr() as u32, self.queued as u32, 0);
            self.queued = 0;
        }
    }

    /// The next event, waiting at most `timeout_ms` (None: it timed out).
    pub fn event(&mut self, timeout_ms: u32) -> Option<Event> {
        self.flush();
        let mut raw = RawEvent { kind: 0, key: 0, x: 0, y: 0, buttons: 0 };
        if syscall(WINDOW_EVENT, timeout_ms, 0, &mut raw as *mut RawEvent as u32) != 1 {
            return None;
        }
        let (x, y, b) = (raw.x as i32, raw.y as i32, raw.buttons);
        Some(match raw.kind {
            1 => Event::Redraw(x, y),
            2 => Event::Key(raw.key),
            3 => Event::MouseDown(x, y, b),
            4 => Event::MouseUp(x, y, b),
            5 => Event::MouseMove(x, y, b),
            _ => Event::Close,
        })
    }

    /// Waits for as long as it takes.
    pub fn wait(&mut self) -> Event {
        loop {
            if let Some(event) = self.event(u32::MAX) {
                return event;
            }
        }
    }
}

impl Drop for Window {
    fn drop(&mut self) {
        self.flush();
        syscall(WINDOW_CLOSE, 0, 0, 0);
    }
}

/// Writes a number into `buffer` and returns it as text.
pub fn num_text(value: i64, buffer: &mut [u8; 20]) -> &str {
    let mut digits = [0u8; 20];
    let (mut n, mut count) = (value.unsigned_abs(), 0);
    loop {
        digits[count] = b'0' + (n % 10) as u8;
        count += 1;
        n /= 10;
        if n == 0 {
            break;
        }
    }
    let mut at = 0;
    if value < 0 {
        buffer[0] = b'-';
        at = 1;
    }
    for i in 0..count {
        buffer[at + i] = digits[count - 1 - i];
    }
    core::str::from_utf8(&buffer[..at + count]).unwrap_or("")
}

// ---- the network ------------------------------------------------------------
// Addresses are u32s: 10.0.2.15 is 0x0A00020F.

#[repr(C)]
pub struct NetInfo {
    pub ip: u32,
    pub mask: u32,
    pub gateway: u32,
    pub dns: u32,
    pub mac: [u8; 6],
    pub card: bool,       // a network card was found
    pub configured: bool, // DHCP gave us an address
}

pub fn net_info() -> NetInfo {
    let mut info = NetInfo { ip: 0, mask: 0, gateway: 0, dns: 0, mac: [0; 6], card: false, configured: false };
    syscall(NET_INFO, 0, 0, &mut info as *mut NetInfo as u32);
    info
}

/// A name ("example.com") or a dotted address to an address.
/// Err(-1): no such name; Err(-2): no network or no answer.
pub fn resolve(name: &str) -> Result<u32, i32> {
    let mut ip = 0u32;
    match syscall(RESOLVE, name.as_ptr() as u32, name.len() as u32, &mut ip as *mut u32 as u32) {
        0 => Ok(ip),
        e => Err(e),
    }
}

/// One ping; the round trip in ms, or None if no reply came in `timeout_ms`.
pub fn ping(ip: u32, sequence: u32, timeout_ms: u32) -> Option<u32> {
    let ms = syscall(PING, ip, sequence, timeout_ms);
    if ms < 0 { None } else { Some(ms as u32) }
}

/// "10.0.2.15"
pub fn ip_text(ip: u32, buffer: &mut [u8; 16]) -> &str {
    let mut at = 0;
    for (i, part) in ip.to_be_bytes().iter().enumerate() {
        let mut n = [0u8; 20];
        for &b in num_text(*part as i64, &mut n).as_bytes() {
            buffer[at] = b;
            at += 1;
        }
        if i < 3 {
            buffer[at] = b'.';
            at += 1;
        }
    }
    core::str::from_utf8(&buffer[..at]).unwrap_or("")
}

/// A TCP connection; closed when dropped.
pub struct Tcp(u32);

impl Tcp {
    /// Err(-1) refused, -2 timed out, -3 no network, -4 too many connections.
    pub fn connect(ip: u32, port: u16) -> Result<Tcp, i32> {
        let id = syscall(TCP_CONNECT, ip, port as u32, 0);
        if id > 0 { Ok(Tcp(id as u32)) } else { Err(id) }
    }

    pub fn send(&self, data: &[u8]) -> bool {
        syscall(TCP_SEND, self.0, data.as_ptr() as u32, data.len() as u32) == data.len() as i32
    }

    /// Waits for data: Some(0) once the other side has closed, None if it broke.
    pub fn receive(&self, buffer: &mut [u8]) -> Option<usize> {
        let n = syscall(TCP_RECEIVE, self.0, buffer.as_mut_ptr() as u32, buffer.len() as u32);
        if n < 0 { None } else { Some(n as usize) }
    }
}

impl Drop for Tcp {
    fn drop(&mut self) {
        syscall(TCP_CLOSE, self.0, 0, 0);
    }
}

// ---- the tiny AI ------------------------------------------------------------------

#[repr(C)]
pub struct AiStats {
    pub text_chars: u32,
    pub commands: u32,
    pub used: u32,  // table slots in use
    pub slots: u32, // of this many
}

/// Teaches the AI some text (pieces of one text can come in several calls).
pub fn ai_learn(text: &[u8]) {
    syscall(AI_LEARN, text.as_ptr() as u32, text.len() as u32, 0);
}

/// Continues the NUL-terminated start in `buffer` (it may be empty); the
/// length of start and continuation together.
pub fn ai_say(buffer: &mut [u8]) -> usize {
    let n = syscall(AI_SAY, buffer.as_mut_ptr() as u32, buffer.len() as u32, 0);
    if n < 0 { 0 } else { n as usize }
}

pub fn ai_stats() -> AiStats {
    let mut s = AiStats { text_chars: 0, commands: 0, used: 0, slots: 0 };
    syscall(AI_STATS, 0, 0, &mut s as *mut AiStats as u32);
    s
}

pub fn ai_forget() {
    syscall(AI_FORGET, 0, 0, 0);
}

// ---- full-screen programs in a terminal -------------------------------------

/// The size of the program's terminal: (columns, rows), below any status bar.
pub fn screen_size() -> (usize, usize) {
    let n = syscall(SCREEN, 0, 0, 0) as u32;
    ((n >> 16) as usize, (n & 0xFFFF) as usize)
}

/// Puts cells (character | colour << 8) at a row and column of the terminal.
pub fn screen_put(row: usize, column: usize, cells: &[u16]) {
    syscall(SCREEN, 1 | (cells.len() as u32) << 8, (row << 16 | column) as u32, cells.as_ptr() as u32);
}

pub fn screen_cursor(row: usize, column: usize) {
    syscall(SCREEN, 2, row as u32, column as u32);
}

pub fn screen_clear() {
    syscall(SCREEN, 3, 0, 0);
}

/// With raw keys on, Ctrl+C reaches the program as key 3 instead of stopping it.
pub fn raw_keys(on: bool) {
    syscall(SCREEN, 4, on as u32, 0);
}
