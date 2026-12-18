//! A tiny AI that learns as you use the OS.
//!
//! It is a character model: it counts which character tends to come after
//! the last 1, 2, 3, 5 and 8 characters, and predicts from the longest of
//! those it has seen before. The counts live in one fixed table of 8192
//! slots (64 KiB). Contexts are found by a hash, and when a slot is wanted
//! for something new, the least-used of two candidates gives way, so the
//! model keeps what it sees often and forgets what it saw once.
//!
//! One model, two uses, kept apart by a tag mixed into every hash:
//! - commands: it learns every command you run, then guesses the rest of the
//!   line you are typing (or the next command) for the shell to show in grey;
//! - text: programs teach it from files and web pages (the `ai` program), and
//!   it writes text in the same style, picking characters at random in
//!   proportion to how often it saw them.
//!
//! What it learns is saved to /etc/ai.model, so it keeps learning across boots.
use crate::c::{self, NoInterrupts};
use core::ffi::{c_char, c_void};

const SLOTS: usize = 8192;
const ORDERS: [usize; 5] = [8, 5, 3, 2, 1];
const LONGEST: usize = 8;
const COMMANDS: u32 = 0x3C;
const TEXT: u32 = 0xC3;
const MAGIC: u32 = 0x3149_4159; // "YAI1"
const PATH: &core::ffi::CStr = c"/etc/ai.model";

/// One context: up to three characters seen after it, with how often.
#[derive(Clone, Copy)]
struct Slot {
    check: u16, // more bits of the hash, to tell contexts apart; 0 = empty
    chars: [u8; 3],
    counts: [u8; 3],
}

impl Slot {
    const EMPTY: Slot = Slot { check: 0, chars: [0; 3], counts: [0; 3] };

    fn total(&self) -> u32 {
        self.counts.iter().map(|&c| c as u32).sum()
    }

    fn add(&mut self, c: u8) {
        if let Some(i) = (0..3).find(|&i| self.chars[i] == c && self.counts[i] > 0) {
            if self.counts[i] == 255 {
                for n in self.counts.iter_mut() {
                    *n /= 2; // keep the proportions, make room to count on
                }
            }
            self.counts[i] += 1;
            return;
        }
        let weakest = (0..3).min_by_key(|&i| self.counts[i]).unwrap_or(0);
        if self.counts[weakest] <= 1 {
            self.chars[weakest] = c;
            self.counts[weakest] = 1;
        } else {
            self.counts[weakest] -= 1; // a newcomer wears the weakest down first
        }
    }

    /// The most likely character and how sure we are (its share, in %).
    fn best(&self) -> (u8, u32, u32) {
        let i = (0..3).max_by_key(|&i| self.counts[i]).unwrap_or(0);
        (self.chars[i], self.counts[i] as u32, self.counts[i] as u32 * 100 / self.total().max(1))
    }
}

#[repr(C)]
struct Model {
    magic: u32,
    text_chars: u32,
    commands: u32,
    tail: [u8; LONGEST], // the end of the last command, to guess the next
    table: [Slot; SLOTS],
}

// All zero, so it takes no room in the kernel file; ai_load sets magic.
static mut MODEL: Model = Model { magic: 0, text_chars: 0, commands: 0, tail: [0; LONGEST], table: [Slot::EMPTY; SLOTS] };
static mut UNSAVED: u32 = 0;
static mut SAVED_AT: u32 = 0;
static mut RANDOM: u32 = 0;

fn with<R>(f: impl FnOnce(&mut Model) -> R) -> R {
    let _guard = NoInterrupts::new();
    f(unsafe { &mut *(&raw mut MODEL) })
}

fn hash(domain: u32, context: &[u8]) -> u32 {
    let mut h = 0x811C_9DC5 ^ domain.wrapping_mul(0x0100_0193) ^ (context.len() as u32) << 24;
    for &b in context {
        h = (h ^ b as u32).wrapping_mul(0x0100_0193);
    }
    h ^ h >> 15
}

impl Model {
    fn find(&mut self, h: u32, create: bool) -> Option<&mut Slot> {
        let check = (h >> 16) as u16 | 1;
        let (a, b) = (h as usize & (SLOTS - 1), (h as usize & (SLOTS - 1)) ^ 1);
        let i = if self.table[a].check == check {
            a
        } else if self.table[b].check == check {
            b
        } else if !create {
            return None;
        } else {
            // the emptier of the two gives way
            let victim = if self.table[a].total() <= self.table[b].total() { a } else { b };
            self.table[victim] = Slot { check, ..Slot::EMPTY };
            victim
        };
        Some(&mut self.table[i])
    }

    fn learn(&mut self, domain: u32, context: &[u8], c: u8) {
        for order in ORDERS {
            if context.len() >= order {
                if let Some(slot) = self.find(hash(domain, &context[context.len() - order..]), true) {
                    slot.add(c);
                }
            }
        }
    }

    /// What follows `context`, from the longest context seen before.
    fn predict(&mut self, domain: u32, context: &[u8]) -> Option<(Slot, usize)> {
        for order in ORDERS {
            if context.len() >= order {
                if let Some(slot) = self.find(hash(domain, &context[context.len() - order..]), false) {
                    if slot.total() > 0 {
                        return Some((*slot, order));
                    }
                }
            }
        }
        None
    }
}

/// The last LONGEST bytes of a ++ b.
fn join_tail(a: &[u8], b: &[u8], out: &mut [u8; LONGEST * 2 + 128]) -> usize {
    let mut n = 0;
    for &x in a.iter().filter(|&&x| x != 0).chain(b.iter()) {
        if n == out.len() {
            out.copy_within(1.., 0);
            n -= 1;
        }
        out[n] = x;
        n += 1;
    }
    n
}

/// Adds c to the end of context[..n], dropping the oldest byte when full.
fn push(context: &mut [u8; LONGEST * 2 + 128], n: &mut usize, c: u8) {
    if *n == context.len() {
        context.copy_within(1.., 0);
        *n -= 1;
    }
    context[*n] = c;
    *n += 1;
}

// ---- for the shell ---------------------------------------------------------------

/// The shell ran `line`: learn it (and that it came after the last one).
#[no_mangle]
pub unsafe extern "C" fn ai_learn_command(line: *const c_char) {
    let line = core::ffi::CStr::from_ptr(line).to_bytes();
    if line.is_empty() || line.len() > 120 {
        return;
    }
    with(|m| {
        let mut context = [0u8; LONGEST * 2 + 128];
        let mut n = join_tail(&m.tail, &[], &mut context);
        for &c in line.iter().chain(b"\n") {
            m.learn(COMMANDS, &context[n.saturating_sub(LONGEST)..n], c);
            push(&mut context, &mut n, c);
        }
        // keep the last few characters, right-aligned (zeros mean nothing)
        let keep = n.min(LONGEST);
        m.tail = [0; LONGEST];
        m.tail[LONGEST - keep..].copy_from_slice(&context[n - keep..n]);
        m.commands += 1;
    });
    UNSAVED += 1;
}

/// Guesses the rest of the command being typed (`typed`, `length` bytes):
/// writes it to `out` and returns its length, or 0 when it isn't sure.
#[no_mangle]
pub unsafe extern "C" fn ai_suggest(typed: *const u8, length: u32, out: *mut u8, capacity: u32) -> u32 {
    let typed = core::slice::from_raw_parts(typed, length as usize);
    let out = core::slice::from_raw_parts_mut(out, capacity as usize);
    with(|m| {
        let mut context = [0u8; LONGEST * 2 + 128];
        let mut n = join_tail(&m.tail, &typed[typed.len().saturating_sub(LONGEST)..], &mut context);
        let mut made = 0;
        while made + 1 < out.len() {
            let Some((slot, order)) = m.predict(COMMANDS, &context[n.saturating_sub(LONGEST)..n]) else { break };
            let (c, count, share) = slot.best();
            // only when it has seen this at least twice and mostly this way
            if count < 2 || share < 60 || order < 2 {
                break;
            }
            if c == b'\n' {
                out[made] = 0;
                return made as u32;
            }
            out[made] = c;
            made += 1;
            push(&mut context, &mut n, c);
        }
        0 // stopped half way: not sure enough to show anything
    })
}

// ---- for programs (the `ai` program) -----------------------------------------------

/// Learns from a piece of text; text arrives in pieces, so the context carries on.
#[no_mangle]
pub unsafe extern "C" fn ai_learn_text(text: *const u8, length: u32) {
    static mut CONTEXT: [u8; LONGEST] = [0; LONGEST];
    let text = core::slice::from_raw_parts(text, length as usize);
    for piece in text.chunks(512) {
        with(|m| {
            let context = &mut *(&raw mut CONTEXT);
            for &raw in piece {
                let c = match raw {
                    b'\r' => continue,
                    b'\t' => b' ',
                    c if c < 32 && c != b'\n' => continue,
                    c => c,
                };
                if c == b' ' && context[LONGEST - 1] == b' ' || c == b'\n' && context[LONGEST - 1] == b'\n' {
                    continue; // runs of spaces and blank lines teach nothing
                }
                m.learn(TEXT, context, c);
                context.copy_within(1.., 0);
                context[LONGEST - 1] = c;
                m.text_chars += 1;
            }
        });
    }
    UNSAVED += 1;
}

/// Writes text continuing `buffer` (a NUL-terminated start, maybe empty)
/// into the rest of it; returns the length of start plus continuation.
#[no_mangle]
pub unsafe extern "C" fn ai_say(buffer: *mut u8, capacity: u32) -> u32 {
    let buffer = core::slice::from_raw_parts_mut(buffer, capacity as usize);
    let mut n = buffer.iter().position(|&b| b == 0).unwrap_or(0);
    let limit = (n + 400).min(buffer.len() - 1);
    if RANDOM == 0 {
        RANDOM = c::timer_milliseconds() | 1;
    }
    while n < limit {
        let next = with(|m| {
            let context = &buffer[n.saturating_sub(LONGEST)..n];
            let (slot, _) = m.predict(TEXT, if context.is_empty() { b" " } else { context })?;
            // pick in proportion to count squared: a bit bolder than plain
            // counts would be, but still surprising sometimes
            let weights = slot.counts.map(|c| c as u32 * c as u32);
            RANDOM ^= RANDOM << 13;
            RANDOM ^= RANDOM >> 17;
            RANDOM ^= RANDOM << 5;
            let mut pick = RANDOM % weights.iter().sum::<u32>().max(1);
            for i in 0..3 {
                if pick < weights[i] {
                    return Some(slot.chars[i]);
                }
                pick -= weights[i];
            }
            None
        });
        let Some(c) = next else { break };
        buffer[n] = c;
        n += 1;
        if n > limit.saturating_sub(100) && matches!(c, b'.' | b'!' | b'?') {
            break; // end on a sentence when there is enough
        }
    }
    buffer[n] = 0;
    n as u32
}

#[repr(C)]
pub struct AiStats {
    text_chars: u32,
    commands: u32,
    used: u32,
    slots: u32,
}

#[no_mangle]
pub unsafe extern "C" fn ai_stats(out: *mut AiStats) {
    with(|m| {
        out.write(AiStats {
            text_chars: m.text_chars,
            commands: m.commands,
            used: m.table.iter().filter(|s| s.check != 0).count() as u32,
            slots: SLOTS as u32,
        })
    });
}

#[no_mangle]
pub unsafe extern "C" fn ai_forget() {
    with(|m| {
        m.table = [Slot::EMPTY; SLOTS];
        (m.text_chars, m.commands, m.tail) = (0, 0, [0; LONGEST]);
    });
    UNSAVED = 1;
    ai_save(1);
}

// ---- keeping it on disk -----------------------------------------------------------

extern "C" {
    fn fs_root() -> *mut c_void;
    fn fs_lookup(cwd: *mut c_void, path: *const c_char) -> *mut c_void;
    fn fs_create(cwd: *mut c_void, path: *const c_char, is_dir: i32, created: *mut *mut c_void) -> i32;
    fn fs_write(file: *mut c_void, data: *const u8, length: u32, append: i32) -> i32;
    fn fs_read_at(file: *const c_void, at: u32, out: *mut u8, length: u32) -> u32;
}

/// Saves the model to /etc/ai.model if it learned something since: at once
/// if `force`, else after 10 changes or 30 s (it is 64 KiB to write).
#[no_mangle]
pub unsafe extern "C" fn ai_save(force: i32) {
    let now = c::timer_milliseconds();
    if UNSAVED == 0 || force == 0 && UNSAVED < 10 && now.wrapping_sub(SAVED_AT) < 30_000 {
        return;
    }
    UNSAVED = 0;
    SAVED_AT = now;
    let root = fs_root();
    let mut file = fs_lookup(root, PATH.as_ptr());
    if file.is_null() {
        fs_create(root, c"/etc".as_ptr(), 1, &mut file);
        file = core::ptr::null_mut();
        fs_create(root, PATH.as_ptr(), 0, &mut file);
    }
    if !file.is_null() {
        fs_write(file, &raw const MODEL as *const u8, core::mem::size_of::<Model>() as u32, 0);
    }
}

/// At boot, once the files are loaded: what it learned before.
#[no_mangle]
pub unsafe extern "C" fn ai_load() {
    let file = fs_lookup(fs_root(), PATH.as_ptr());
    let size = core::mem::size_of::<Model>() as u32;
    if !file.is_null() && fs_read_at(file, 0, &raw mut MODEL as *mut u8, size) == size && MODEL.magic == MAGIC {
        return;
    }
    ai_forget_quietly();
}

unsafe fn ai_forget_quietly() {
    with(|m| {
        m.magic = MAGIC;
        m.table = [Slot::EMPTY; SLOTS];
        (m.text_chars, m.commands, m.tail) = (0, 0, [0; LONGEST]);
    });
}
