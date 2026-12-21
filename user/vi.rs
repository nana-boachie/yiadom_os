//! vi: edit a text file, like the classic vi: operators and motions, visual mode, :s and :g, registers, marks, macros, undo and redo.
//!
//! On the desktop it opens a window of its own; in text mode (or with no
//! free tile) it draws in its terminal. The text lives in one flat buffer
//! that always ends with a newline. Undo works by comparing the text with
//! a copy taken after the last change and storing only the part that
//! differs. Commands read keys one at a time through `key()`, which also
//! replays keys for `.`, macros and dot-repeat.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const MAX_FILE: usize = 256 * 1024;
const TEXT_CAP: usize = 384 * 1024;
const UNDO_CAP: usize = 400 * 1024;
const REG_CAP: usize = 288 * 1024;
const MAXC: usize = 128;
const MAXR: usize = 64;
const NONE: usize = usize::MAX;
const HIST: usize = 16;

const ESC: u32 = 27;
const BS: u32 = 8;
const ENTER: u32 = 10;
const K_UP: u32 = 0x80;
const K_DOWN: u32 = 0x81;
const K_LEFT: u32 = 0x82;
const K_RIGHT: u32 = 0x83;
const K_HOME: u32 = 0x84;
const K_END: u32 = 0x85;
const K_DEL: u32 = 0x86;
const K_PGUP: u32 = 0x87;
const K_PGDN: u32 = 0x88;
const K_CLICK: u32 = 0x200;
const K_DRAG: u32 = 0x201;
const K_NONE: u32 = 0x2FF;

const fn ctrl(c: u8) -> u32 {
    (c & 0x1F) as u32
}

// Colours: VGA attributes, background * 16 + foreground.
const A_TEXT: u8 = 0x07;
const A_TILDE: u8 = 0x09;
const A_NUM: u8 = 0x08;
const A_MODE: u8 = 0x0E;
const A_ERR: u8 = 0x4F;
const A_VIS: u8 = 0x1F;
const A_FOUND: u8 = 0x60;
const A_CUR: u8 = 0x70;
const A_ICUR: u8 = 0xE0;
/// The desktop's 16 colours, so a vi window matches the terminals.
const PALETTE: [u32; 16] = [
    0x0C0E12, 0x2B4F81, 0x4E9A06, 0x06989A, 0xCC3333, 0x8E5BA8, 0xC4A000, 0xC8CCD0,
    0x5C6370, 0x6FA8F5, 0x8AE234, 0x34E2E2, 0xFF6B6B, 0xD49BE8, 0xFCE94F, 0xF5F7FA,
];
const SPACES: [u8; 64] = [b' '; 64];

const HELP: &[u8] = b"vi keys (Esc goes back to normal mode)
 move     h j k l  w b e ge  0 ^ $  gg G  f t F T ; ,  % { }  H M L
          Ctrl+D Ctrl+U Ctrl+F Ctrl+B Ctrl+E Ctrl+Y  zz zt zb
 insert   i a I A o O  R replace  Ctrl+W Ctrl+U Ctrl+R x (register)
 edit     x X r J gJ ~ .  u undo  Ctrl+R redo  Ctrl+A Ctrl+X numbers
 change   d c y < > g~ gu gU, then a motion, a text object or the
          same key again (dd cc yy >>). D C S s Y. Objects: iw aw iW
          aW i\" a\" i' a' i( a( i{ a{ i[ a[ i< a< ip ap
 paste    p P  \"a to \"z name registers (\"A appends), \"_ discards
 macros   qa ... q records into a, @a plays it, @@ again, @: last :
 visual   v V Ctrl+V, then d c y < > ~ u U r J p I A : o gv
 search   / ? n N * #  (. * \\+ \\= ^ $ [a-z] \\< \\> \\s \\d \\w)  :noh
 marks    ma 'a `a '' and '< '> for the last visual selection
 files    :w :w name :q :q! :wq :x ZZ ZQ :e name :e! :r name :sav name
 lines    :N  :s/old/new/g  :%s///gi  :g/pat/d  :v/pat/d  :g/pat/s///
          :d :y :m N :t N :j :> :< :pu x :k a  (ranges: 1,5 . $ % 'a,'b)
 options  :set nu wrap ic hls ai et ts=4 (no... turns off)  :reg :marks";

#[derive(Clone, Copy, PartialEq)]
enum Kind {
    Excl,
    Incl,
    Line,
    Block,
}

#[derive(Clone, Copy)]
struct Reg {
    off: usize,
    len: usize,
    kind: Kind,
}

/// A small text builder for messages.
struct Text {
    b: [u8; 160],
    n: usize,
}

impl Text {
    fn new() -> Text {
        Text { b: [0; 160], n: 0 }
    }
    fn s(&mut self, s: &[u8]) -> &mut Text {
        for &c in s {
            if self.n < self.b.len() {
                self.b[self.n] = c;
                self.n += 1;
            }
        }
        self
    }
    fn num(&mut self, v: usize) -> &mut Text {
        let mut d = [0u8; 20];
        let s = num_text(v as i64, &mut d);
        self.s(s.as_bytes())
    }
    fn get(&self) -> &[u8] {
        &self.b[..self.n]
    }
}

fn take(bytes: usize) -> &'static mut [u8] {
    match alloc(bytes + 4) {
        Some(m) => {
            let skip = (4 - (m.as_ptr() as usize & 3)) & 3;
            &mut m[skip..skip + bytes]
        }
        None => {
            eprint("vi: not enough memory\n");
            exit(1)
        }
    }
}

fn take16(count: usize) -> &'static mut [u16] {
    let m = take(count * 2);
    unsafe { core::slice::from_raw_parts_mut(m.as_mut_ptr() as *mut u16, count) }
}

fn take32(count: usize) -> &'static mut [u32] {
    let m = take(count * 4);
    unsafe { core::slice::from_raw_parts_mut(m.as_mut_ptr() as *mut u32, count) }
}

/// A view of bytes that does not keep `self` borrowed. Used only for
/// memory that the code reading it does not change at the same time.
fn det(s: &[u8]) -> &'static [u8] {
    unsafe { core::slice::from_raw_parts(s.as_ptr(), s.len()) }
}

fn as_str(s: &[u8]) -> &str {
    unsafe { core::str::from_utf8_unchecked(s) }
}

fn is_word(c: u8) -> bool {
    c.is_ascii_alphanumeric() || c == b'_' || c >= 0x80
}

fn is_blank(c: u8) -> bool {
    c == b' ' || c == b'\t'
}

fn class(c: u8, big: bool) -> u8 {
    if c == b' ' || c == b'\t' || c == b'\n' {
        0
    } else if big || is_word(c) {
        1
    } else {
        2
    }
}

fn digits(mut v: usize) -> usize {
    let mut d = 1;
    while v >= 10 {
        v /= 10;
        d += 1;
    }
    d
}

fn rd(b: &[u8], i: usize) -> usize {
    u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]) as usize
}

fn wr(b: &mut [u8], i: usize, v: usize) {
    b[i..i + 4].copy_from_slice(&(v as u32).to_le_bytes());
}

fn adj(m: &mut usize, at: usize, removed: usize, added: usize) {
    if *m != NONE && *m >= at {
        *m = if *m < at + removed { at } else { *m - removed + added };
    }
}

fn put(scr: &mut [u16], cols: usize, row: usize, col: usize, s: &[u8], a: u8) {
    for (k, &c) in s.iter().enumerate() {
        let x = col + k;
        if x >= cols {
            break;
        }
        let c = if c < 32 { b'?' } else { c };
        scr[row * cols + x] = c as u16 | (a as u16) << 8;
    }
}

/// How many bytes the regular-expression item at `i` takes.
fn atom_len(pat: &[u8], i: usize) -> usize {
    match pat[i] {
        b'\\' if i + 1 < pat.len() => 2,
        b'[' => {
            let mut j = i + 1;
            if pat.get(j) == Some(&b'^') {
                j += 1;
            }
            if pat.get(j) == Some(&b']') {
                j += 1;
            }
            while j < pat.len() && pat[j] != b']' {
                j += 1;
            }
            if j < pat.len() { j + 1 - i } else { 1 }
        }
        _ => 1,
    }
}

fn reg_index(r: u32) -> Option<usize> {
    if r >= 128 {
        return None;
    }
    let c = r as u8;
    match c {
        b'"' => Some(0),
        b'a'..=b'z' => Some(1 + (c - b'a') as usize),
        b'A'..=b'Z' => Some(1 + (c - b'A') as usize),
        b'0' => Some(27),
        _ => None,
    }
}

/// Does `name` spell ex command `long`, at least as far as `short`?
fn is(name: &[u8], short: &[u8], long: &[u8]) -> bool {
    name.len() >= short.len() && name.len() <= long.len() && long.starts_with(name) && name.starts_with(short)
}

struct Ed {
    t: &'static mut [u8],
    n: usize,
    sh: &'static mut [u8],
    shn: usize,
    lo: usize,
    changed: bool,
    did: bool,
    u: &'static mut [u8],
    u_top: usize,
    u_red: usize,
    depth: usize,
    saved: usize,
    r: &'static mut [u8],
    r_used: usize,
    r_tmp: usize,
    r_full: bool,
    regs: [Reg; 29],
    unnamed: usize,
    scr: &'static mut [u16],
    old: &'static mut [u16],
    map: &'static mut [u32],
    feed: &'static mut [u8],
    feed_n: usize,
    rec: &'static mut [u8],
    rec_n: usize,
    rec_on: bool,
    rec_bad: bool,
    last: &'static mut [u8],
    last_n: usize,
    mac: &'static mut [u8],
    mac_n: usize,
    mac_reg: u8,
    last_mac: u32,
    more: &'static mut [u8],
    more_n: usize,
    hist: &'static mut [u8],
    hist_len: [u8; HIST],
    hist_n: usize,
    cmd: [u8; 128],
    cmd_n: usize,
    lastex: [u8; 128],
    lastex_n: usize,
    cur: usize,
    want: usize,
    top: usize,
    left: usize,
    vstart: usize,
    ins_end: usize,
    rows: usize,
    cols: usize,
    gut: usize,
    tc: usize,
    pw: i32,
    ph: i32,
    path: [u8; 128],
    plen: usize,
    msg: Text,
    merr: bool,
    pat: [u8; 128],
    patn: usize,
    back: bool,
    hl: bool,
    sub: [u8; 128],
    subn: usize,
    nu: bool,
    wrap: bool,
    ts: usize,
    ic: bool,
    hls: bool,
    ai: bool,
    et: bool,
    marks: [usize; 29],
    mode: u32,
    lastv: (u32, usize, usize),
    fkind: u8,
    fch: u8,
    vert: bool,
    win: Option<Window>,
    full: bool,
    crow: usize,
    ccol: usize,
    mpos: usize,
    ppos: usize,
    quit: bool,
}

impl Ed {
    // ---- the text --------------------------------------------------------

    fn b(&self, p: usize) -> u8 {
        if p < self.n { self.t[p] } else { b'\n' }
    }

    fn ls(&self, p: usize) -> usize {
        let mut i = p.min(self.n - 1);
        while i > 0 && self.t[i - 1] != b'\n' {
            i -= 1;
        }
        i
    }

    fn le(&self, p: usize) -> usize {
        let mut i = p.min(self.n - 1);
        while self.t[i] != b'\n' {
            i += 1;
        }
        i
    }

    fn next(&self, p: usize) -> Option<usize> {
        let e = self.le(p);
        if e + 1 < self.n { Some(e + 1) } else { None }
    }

    fn prev(&self, p: usize) -> Option<usize> {
        let s = self.ls(p);
        if s == 0 { None } else { Some(self.ls(s - 1)) }
    }

    fn line_no(&self, p: usize) -> usize {
        1 + self.t[..p.min(self.n)].iter().filter(|&&c| c == b'\n').count()
    }

    fn lines(&self) -> usize {
        self.line_no(self.n - 1)
    }

    fn line_at(&self, no: usize) -> usize {
        if no <= 1 {
            return 0;
        }
        let mut k = 1;
        for i in 0..self.n - 1 {
            if self.t[i] == b'\n' {
                k += 1;
                if k == no {
                    return i + 1;
                }
            }
        }
        self.ls(self.n - 1)
    }

    fn empty(&self, s: usize) -> bool {
        self.b(s) == b'\n'
    }

    fn first_nb(&self, s: usize) -> usize {
        let mut p = s;
        while is_blank(self.b(p)) {
            p += 1;
        }
        p
    }

    /// Width on screen of character c at display column x.
    fn cw(&self, c: u8, x: usize) -> usize {
        if c == b'\t' { self.ts - x % self.ts } else { 1 }
    }

    fn col(&self, p: usize) -> usize {
        let mut x = 0;
        let mut q = self.ls(p);
        while q < p {
            x += self.cw(self.t[q], x);
            q += 1;
        }
        x
    }

    fn width(&self, s: usize) -> usize {
        self.col(self.le(s))
    }

    /// The character of the line at `s` that covers display column `col`.
    fn at_col(&self, s: usize, col: usize, end_ok: bool) -> usize {
        let e = self.le(s);
        let (mut x, mut p) = (0, s);
        while p < e {
            let w = self.cw(self.t[p], x);
            if x + w > col {
                break;
            }
            x += w;
            p += 1;
        }
        if p == e && !end_ok && p > s { p - 1 } else { p }
    }

    /// Where display column `col` starts on the line at `s`; with `pad`,
    /// a shorter line is filled out with spaces.
    fn col_pos(&mut self, s: usize, col: usize, pad: bool) -> Option<usize> {
        let e = self.le(s);
        let (mut x, mut p) = (0, s);
        while p < e && x < col {
            x += self.cw(self.t[p], x);
            p += 1;
        }
        if x < col {
            if !pad {
                return None;
            }
            let k = col - x;
            if !self.spaces(p, k) {
                return None;
            }
            p += k;
        }
        Some(p)
    }

    fn touch(&mut self, p: usize) {
        self.changed = true;
        self.did = true;
        if p < self.lo {
            self.lo = p;
        }
    }

    fn adjust(&mut self, at: usize, removed: usize, added: usize) {
        for m in self.marks.iter_mut() {
            adj(m, at, removed, added);
        }
        adj(&mut self.top, at, removed, added);
        adj(&mut self.vstart, at, removed, added);
        adj(&mut self.lastv.1, at, removed, added);
        adj(&mut self.lastv.2, at, removed, added);
    }

    fn ins(&mut self, at: usize, src: &[u8]) -> bool {
        let l = src.len();
        if l == 0 {
            return true;
        }
        if self.n + l > self.t.len() {
            self.err(b"Not enough room: the text would be too big");
            return false;
        }
        self.t.copy_within(at..self.n, at + l);
        self.t[at..at + l].copy_from_slice(src);
        self.n += l;
        self.touch(at);
        self.adjust(at, 0, l);
        true
    }

    fn spaces(&mut self, at: usize, mut k: usize) -> bool {
        while k > 0 {
            let w = k.min(SPACES.len());
            if !self.ins(at, &SPACES[..w]) {
                return false;
            }
            k -= w;
        }
        true
    }

    /// Copies t[a..b] to `at`, which may be anywhere.
    fn dup(&mut self, a: usize, b: usize, at: usize) -> bool {
        let l = b - a;
        if l == 0 {
            return true;
        }
        if self.n + l > self.t.len() {
            self.err(b"Not enough room: the text would be too big");
            return false;
        }
        self.t.copy_within(at..self.n, at + l);
        self.n += l;
        if a >= at {
            self.t.copy_within(a + l..b + l, at);
        } else if b <= at {
            self.t.copy_within(a..b, at);
        } else {
            self.t.copy_within(a..at, at);
            self.t.copy_within(at + l..b + l, at + (at - a));
        }
        self.touch(at);
        self.adjust(at, 0, l);
        true
    }

    fn del(&mut self, a: usize, b: usize) {
        let b = b.min(self.n);
        if a >= b {
            return;
        }
        self.t.copy_within(b..self.n, a);
        self.n -= b - a;
        self.touch(a);
        self.adjust(a, b - a, 0);
        if self.n == 0 || self.t[self.n - 1] != b'\n' {
            self.t[self.n] = b'\n';
            self.n += 1;
        }
    }

    fn set(&mut self, p: usize, c: u8) {
        if self.t[p] != c {
            self.t[p] = c;
            self.touch(p);
        }
    }

    fn fix_normal(&mut self) {
        if self.cur >= self.n {
            self.cur = self.n - 1;
        }
        if self.t[self.cur] == b'\n' && self.cur > self.ls(self.cur) {
            self.cur -= 1;
        }
    }

    fn set_want(&mut self) {
        self.want = self.col(self.cur);
    }

    fn dirty(&self) -> bool {
        self.changed || self.depth != self.saved
    }

    // ---- undo and redo ---------------------------------------------------
    // One arena holds two stacks: undo steps grow up from the bottom, redo
    // steps grow down from the top. A step is [at][len][saved length][saved
    // bytes][total]: put the saved bytes in place of len bytes at `at`.
    // Applying a step pushes its opposite onto the other stack, so each
    // step stores only one side of a change.

    /// Stores what changed since the last call as one undo step.
    fn commit(&mut self) {
        if !self.changed {
            return;
        }
        self.changed = false;
        let (sn, n) = (self.shn, self.n);
        let mut p = self.lo.min(sn).min(n);
        while p < sn && p < n && self.sh[p] == self.t[p] {
            p += 1;
        }
        let mut s = 0;
        while s < sn - p && s < n - p && self.sh[sn - 1 - s] == self.t[n - 1 - s] {
            s += 1;
        }
        let (ol, nl) = (sn - p - s, n - p - s);
        self.lo = NONE;
        if ol + nl > 0 {
            self.u_red = self.u.len(); // a new change forgets the undone steps
            if self.saved != NONE && self.saved > self.depth {
                self.saved = NONE;
            }
            self.depth += 1;
            let old = det(&self.sh[p..p + ol]);
            self.push_step(false, p, nl, old, 0);
        }
        self.sh[p..n].copy_from_slice(&self.t[p..n]);
        self.shn = n;
    }

    /// Drops the oldest undo steps until `need` bytes are free, keeping
    /// the newest `keep` bytes of the undo stack.
    fn make_room(&mut self, need: usize, keep: usize) -> bool {
        while self.u_red - self.u_top < need {
            if self.u_top == 0 {
                return false;
            }
            let first = 16 + rd(self.u, 8);
            if self.u_top - first < keep {
                return false;
            }
            self.u.copy_within(first..self.u_top, 0);
            self.u_top -= first;
        }
        true
    }

    fn push_step(&mut self, redo: bool, at: usize, len: usize, saved: &[u8], keep: usize) -> bool {
        let total = 16 + saved.len();
        if !self.make_room(total, keep) {
            if redo {
                self.u_red = self.u.len();
            } else {
                self.u_top = 0;
            }
            return false;
        }
        let s = if redo { self.u_red - total } else { self.u_top };
        wr(self.u, s, at);
        wr(self.u, s + 4, len);
        wr(self.u, s + 8, saved.len());
        self.u[s + 12..s + 12 + saved.len()].copy_from_slice(saved);
        wr(self.u, s + 12 + saved.len(), total);
        if redo {
            self.u_red = s;
        } else {
            self.u_top += total;
        }
        true
    }

    fn undo(&mut self, redo: bool) -> bool {
        self.commit();
        if (!redo && self.u_top == 0) || (redo && self.u_red == self.u.len()) {
            self.err(if redo { b"Already at newest change" } else { b"Already at oldest change" });
            return false;
        }
        let s = if redo { self.u_red } else { self.u_top - rd(self.u, self.u_top - 4) };
        let (p, len, sl) = (rd(self.u, s), rd(self.u, s + 4), rd(self.u, s + 8));
        let total = 16 + sl;
        if self.n - len + sl > self.t.len() {
            self.err(b"Not enough room to undo");
            return false;
        }
        // keep what is there now on the other stack, then put the step in
        let now = det(&self.t[p..p + len]);
        if redo {
            self.push_step(false, p, sl, now, 0);
        } else {
            self.push_step(true, p, sl, now, total);
        }
        let s = if redo { s } else { self.u_top - total }; // the undo stack may have moved down
        let saved = det(&self.u[s + 12..s + 12 + sl]);
        self.t.copy_within(p + len..self.n, p + sl);
        self.n = self.n - len + sl;
        self.t[p..p + sl].copy_from_slice(saved);
        self.adjust(p, len, sl);
        if redo {
            self.u_red = s + total;
            self.depth += 1;
        } else {
            self.u_top = s;
            self.depth -= 1;
        }
        let n = self.n;
        self.sh[p..n].copy_from_slice(&self.t[p..n]);
        self.shn = n;
        self.changed = false;
        self.lo = NONE;
        self.cur = p.min(n - 1);
        true
    }

    // ---- registers -------------------------------------------------------
    // All registers share one arena. A register being written is built at
    // the end of the arena (from r_tmp) and becomes the register in reg_end.

    fn reg_cut(&mut self, o: usize, l: usize) {
        self.r.copy_within(o + l..self.r_used, o);
        self.r_used -= l;
        for g in self.regs.iter_mut() {
            if g.len > 0 && g.off > o {
                g.off -= l;
            }
        }
    }

    fn reg_begin(&mut self, i: usize, append: bool) {
        let g = self.regs[i];
        self.r_full = false;
        if append && g.len > 0 {
            if g.off + g.len != self.r_used {
                if self.r_used + g.len > self.r.len() {
                    self.r_full = true;
                    self.r_tmp = self.r_used;
                    return;
                }
                self.r.copy_within(g.off..g.off + g.len, self.r_used);
                self.r_used += g.len;
                self.regs[i].len = 0;
                self.reg_cut(g.off, g.len);
            }
            self.r_tmp = self.r_used - g.len;
            return;
        }
        if g.len > 0 {
            self.regs[i].len = 0;
            self.reg_cut(g.off, g.len);
        }
        self.r_tmp = self.r_used;
    }

    fn reg_put(&mut self, a: usize, b: usize) {
        let l = b - a;
        if self.r_used + l > self.r.len() {
            self.r_full = true;
            return;
        }
        self.r[self.r_used..self.r_used + l].copy_from_slice(&self.t[a..b]);
        self.r_used += l;
    }

    fn reg_bytes(&mut self, s: &[u8]) {
        if self.r_used + s.len() > self.r.len() {
            self.r_full = true;
            return;
        }
        self.r[self.r_used..self.r_used + s.len()].copy_from_slice(s);
        self.r_used += s.len();
    }

    fn reg_end(&mut self, i: usize, kind: Kind) {
        if self.r_full {
            self.r_used = self.r_tmp;
            self.regs[i].len = 0;
            self.err(b"Too much text to keep in a register");
            return;
        }
        self.regs[i] = Reg { off: self.r_tmp, len: self.r_used - self.r_tmp, kind };
    }

    /// Starts writing the register a yank or delete goes to; None for "_.
    fn reg_target(&mut self, reg: u32, yank: bool) -> Option<usize> {
        if reg == b'_' as u32 {
            return None;
        }
        let named = reg < 128 && (reg as u8).is_ascii_alphabetic();
        let i = if named { reg_index(reg)? } else if yank { 27 } else { 0 };
        self.reg_begin(i, named && (reg as u8).is_ascii_uppercase());
        self.unnamed = i;
        Some(i)
    }

    fn yank(&mut self, reg: u32, a: usize, b: usize, kind: Kind, yank: bool) {
        if let Some(i) = self.reg_target(reg, yank) {
            self.reg_put(a, b);
            self.reg_end(i, kind);
        }
    }

    fn reg_of(&self, reg: u32) -> Option<Reg> {
        let i = if reg == 0 || reg == b'"' as u32 { self.unnamed } else { reg_index(reg)? };
        let g = self.regs[i];
        if g.len == 0 { None } else { Some(g) }
    }

    fn reg_text(&self, g: Reg) -> &'static [u8] {
        det(&self.r[g.off..g.off + g.len])
    }

    // ---- messages and input ----------------------------------------------

    fn say(&mut self, s: &[u8]) {
        self.msg.n = 0;
        self.msg.s(s);
        self.merr = false;
    }

    fn err(&mut self, s: &[u8]) {
        self.say(s);
        self.merr = true;
        self.feed_n = 0; // stop a macro or repeat that went wrong
    }

    fn show(&mut self, s: &[u8]) {
        let n = s.len().min(self.more.len());
        self.more[..n].copy_from_slice(&s[..n]);
        self.more_n = n;
    }

    /// Queues keys to be read before the keyboard: for ., @ and macros.
    fn push(&mut self, s: &[u8]) -> bool {
        if self.feed_n + s.len() > self.feed.len() {
            self.err(b"Too many keys to replay");
            return false;
        }
        for &c in s.iter().rev() {
            self.feed[self.feed_n] = c;
            self.feed_n += 1;
        }
        true
    }

    fn note(&mut self, k: u32) {
        if self.rec_on {
            if k < 0x100 && self.rec_n < self.rec.len() {
                self.rec[self.rec_n] = k as u8;
                self.rec_n += 1;
            } else {
                self.rec_bad = true;
            }
        }
    }

    /// The next key: replayed keys first, then the keyboard (drawing the
    /// screen while it waits).
    fn key(&mut self) -> u32 {
        loop {
            if self.feed_n > 0 {
                self.feed_n -= 1;
                let k = self.feed[self.feed_n] as u32;
                self.note(k);
                return k;
            }
            self.render();
            let k = self.input();
            if k == K_NONE {
                continue;
            }
            if self.more_n > 0 {
                self.more_n = 0;
                self.full = true;
                continue;
            }
            if self.mac_reg != 0 && k < 0x100 && self.mac_n < self.mac.len() {
                self.mac[self.mac_n] = k as u8;
                self.mac_n += 1;
            }
            self.note(k);
            return k;
        }
    }

    fn input(&mut self) -> u32 {
        let event = match self.win.as_mut() {
            Some(w) => w.wait(),
            None => return get_key() as u32,
        };
        match event {
            Event::Redraw(w, h) => {
                self.cols = ((w / 8).max(0) as usize).min(MAXC);
                self.rows = ((h / 16).max(0) as usize).min(MAXR);
                self.pw = w;
                self.ph = h;
                self.full = true;
                K_NONE
            }
            Event::Key(k) => k as u32,
            Event::MouseDown(x, y, b) if b & 1 != 0 => match self.cell(x, y) {
                Some(p) => {
                    self.mpos = p;
                    self.ppos = p;
                    K_CLICK
                }
                None => K_NONE,
            },
            Event::MouseMove(x, y, b) if b & 1 != 0 => match self.cell(x, y) {
                Some(p) if p != self.mpos => {
                    self.mpos = p;
                    K_DRAG
                }
                _ => K_NONE,
            },
            Event::Close => self.close(),
            _ => K_NONE,
        }
    }

    /// The text position under a mouse position in the window.
    fn cell(&self, x: i32, y: i32) -> Option<usize> {
        if x < 0 || y < 0 {
            return None;
        }
        let (c, r) = (x as usize / 8, y as usize / 16);
        if r + 1 >= self.rows || c >= self.cols {
            return None;
        }
        let v = self.map[r * self.cols + c];
        if v == u32::MAX { None } else { Some(v as usize) }
    }

    /// Alt+Q on the window: save any changes (to /home/unsaved.txt if the
    /// text has no name yet), then stop.
    fn close(&mut self) -> ! {
        if self.dirty() {
            if self.plen == 0 {
                let p = b"/home/unsaved.txt";
                self.path[..p.len()].copy_from_slice(p);
                self.plen = p.len();
            }
            let path = self.path;
            if self.write(&path[..self.plen], 0, self.n, true) {
                print("vi: saved ");
                print_bytes(&path[..self.plen]);
                print("\n");
            }
        }
        self.leave();
        exit(0)
    }

    fn leave(&mut self) {
        if self.win.is_some() {
            self.win = None;
        } else {
            screen_clear();
            raw_keys(false);
        }
    }

    // ---- the screen ------------------------------------------------------

    fn rows_of(&self, s: usize) -> usize {
        if !self.wrap {
            return 1;
        }
        let w = self.width(s);
        if w == 0 { 1 } else { (w + self.tc - 1) / self.tc }
    }

    fn text_rows(&self) -> usize {
        self.rows.saturating_sub(1).max(1)
    }

    fn layout(&mut self) {
        if self.win.is_none() {
            let (c, r) = screen_size();
            let (c, r) = (c.min(MAXC), r.min(MAXR));
            if c != self.cols || r != self.rows {
                self.cols = c;
                self.rows = r;
                self.full = true;
            }
        }
        self.gut = if self.nu { digits(self.lines()).max(3) + 1 } else { 0 };
        self.tc = if self.cols > self.gut + 1 { self.cols - self.gut } else { 1 };
    }

    /// The line start `want` rows above the line at `cl`.
    fn back_rows(&self, cl: usize, want: usize) -> usize {
        let mut t = cl;
        let mut used = self.rows_of(cl);
        while t > 0 {
            let p = self.ls(t - 1);
            let r = self.rows_of(p);
            if used + r > want + 1 {
                break;
            }
            used += r;
            t = p;
        }
        t
    }

    /// Moves the view so the cursor can be seen.
    fn scroll(&mut self) {
        let tr = self.text_rows();
        self.top = self.ls(self.top.min(self.n - 1));
        let cl = self.ls(self.cur);
        if cl < self.top {
            let (mut k, mut p) = (0, cl);
            while p < self.top && k <= tr {
                p = self.le(p) + 1;
                k += 1;
            }
            self.top = if k > tr { self.back_rows(cl, tr / 2) } else { cl };
        } else {
            let (mut used, mut p, mut far) = (0, self.top, false);
            while p < cl {
                used += self.rows_of(p);
                if used > 2 * tr {
                    far = true;
                    break;
                }
                p = self.le(p) + 1;
            }
            if far {
                self.top = self.back_rows(cl, tr / 2);
            } else {
                used += self.rows_of(cl);
                while used > tr && self.top < cl {
                    used -= self.rows_of(self.top);
                    self.top = self.le(self.top) + 1;
                }
            }
        }
        if self.wrap {
            self.left = 0;
        } else {
            let x = self.col(self.cur);
            if x < self.left {
                self.left = x;
            } else if x >= self.left + self.tc {
                self.left = x + 1 - self.tc;
            }
        }
    }

    fn render(&mut self) {
        self.layout();
        if self.rows < 2 || self.cols < 8 {
            return;
        }
        self.scroll();
        let (cols, tr, gut, tc) = (self.cols, self.rows - 1, self.gut, self.tc);
        let blank = b' ' as u16 | (A_TEXT as u16) << 8;
        for i in 0..self.rows * cols {
            self.scr[i] = blank;
            self.map[i] = u32::MAX;
        }
        // the selection
        let vm = self.mode;
        let (vs, ve) = (self.vstart.min(self.cur), self.vstart.max(self.cur));
        let (va, vb) = if vm == b'V' as u32 { (self.ls(vs), self.le(ve)) } else { (vs, ve) };
        let (c1, c2, eol) = if vm == 0x16 { self.block_cols() } else { (0, 0, false) };
        let visual = vm == b'v' as u32 || vm == b'V' as u32 || vm == 0x16;
        let hl = self.hls && self.hl && self.patn > 0;
        let mut hl_end = 0;
        let (mut p, mut row, mut no) = (self.top, 0, self.line_no(self.top));
        self.crow = NONE;
        while row < tr {
            if p >= self.n {
                put(self.scr, cols, row, 0, b"~", A_TILDE);
                row += 1;
                continue;
            }
            let e = self.le(p);
            let used = self.rows_of(p);
            if gut > 0 {
                let mut d = [0u8; 20];
                let s = num_text(no as i64, &mut d).as_bytes();
                put(self.scr, cols, row, gut - 1 - s.len().min(gut - 1), s, A_NUM);
            }
            let skip = if self.wrap { 0 } else { self.left };
            let (mut x, mut q) = (0, p);
            loop {
                let c = if q < e { self.t[q] } else { b' ' };
                let w = if q < e { self.cw(c, x) } else { 1 };
                let mut a = A_TEXT;
                if hl && q < e {
                    if q >= hl_end {
                        if let Some(m) = self.re_at(q) {
                            if m > q {
                                hl_end = m;
                            }
                        }
                    }
                    if q < hl_end {
                        a = A_FOUND;
                    }
                }
                if visual && q >= va && q <= vb {
                    let inside = vm != 0x16 || (q < e && x + w > c1 && (eol || x <= c2));
                    if inside && (q < e || vm != 0x16) {
                        a = A_VIS;
                    }
                }
                let glyph = if q == e || c == b'\t' { b' ' } else if c < 32 { b'?' } else { c };
                for k in 0..w {
                    let dx = x + k;
                    if dx < skip {
                        continue;
                    }
                    let col = dx - skip;
                    let (mut r, mut cc) = if self.wrap { (row + col / tc, col % tc) } else { (row, col) };
                    let mut clamped = false;
                    if q == e && self.wrap && r >= row + used {
                        r = row + used - 1; // the end of a line that exactly fills its rows
                        cc = tc - 1;
                        clamped = true;
                    } else if q == e && !self.wrap && cc >= tc {
                        cc = tc - 1;
                        clamped = true;
                    }
                    if cc >= tc || r >= tr {
                        continue;
                    }
                    let i = r * cols + gut + cc;
                    if !clamped {
                        self.scr[i] = glyph as u16 | (a as u16) << 8;
                        self.map[i] = q as u32;
                    }
                    if q == self.cur && k == 0 {
                        self.crow = r;
                        self.ccol = gut + cc;
                    }
                }
                x += w;
                if q == e {
                    break;
                }
                q += 1;
            }
            // clicks past the end of a line land on its end
            for r in row..(row + used).min(tr) {
                for cc in 0..tc {
                    let i = r * cols + gut + cc;
                    if self.map[i] == u32::MAX {
                        self.map[i] = e as u32;
                    }
                }
            }
            row += used;
            no += 1;
            p = e + 1;
        }
        if self.more_n > 0 {
            self.draw_more();
        } else {
            self.status();
        }
        if self.win.is_some() && self.crow != NONE {
            let i = self.crow * cols + self.ccol;
            let insert = matches!(self.mode as u8, b'i' | b'R' | b':' | b'/' | b'?');
            let a = if insert { A_ICUR } else { A_CUR };
            self.scr[i] = (self.scr[i] & 0xFF) | (a as u16) << 8;
        }
        self.flush();
    }

    fn draw_more(&mut self) {
        let cols = self.cols;
        let text = det(&self.more[..self.more_n]);
        // long lines wrap onto as many rows as they need
        let rows_of = |l: &[u8]| (l.len().max(1) + cols - 1) / cols;
        let count: usize = text.split(|&c| c == b'\n').map(rows_of).sum();
        let room = self.rows - 1;
        let skip = count.saturating_sub(room);
        let first = room - (count - skip);
        let blank = b' ' as u16 | (A_TEXT as u16) << 8;
        for i in first * cols..self.rows * cols {
            self.scr[i] = blank;
        }
        let mut row = 0;
        for line in text.split(|&c| c == b'\n') {
            for chunk in 0..rows_of(line) {
                if row >= skip {
                    let part = &line[(chunk * cols).min(line.len())..((chunk + 1) * cols).min(line.len())];
                    put(self.scr, cols, first + row - skip, 0, part, A_TEXT);
                }
                row += 1;
            }
        }
        let r = self.rows - 1;
        put(self.scr, cols, r, 0, b"Press any key to continue", A_MODE);
        self.crow = r;
        self.ccol = 25.min(cols - 1);
    }

    fn status(&mut self) {
        let (r, cols) = (self.rows - 1, self.cols);
        let m = self.mode as u8;
        if m == b':' || m == b'/' || m == b'?' {
            let n = self.cmd_n;
            let skip = (n + 2).saturating_sub(cols);
            put(self.scr, cols, r, 0, &[m], A_TEXT);
            put(self.scr, cols, r, 1, &self.cmd[skip..n], A_TEXT);
            self.crow = r;
            self.ccol = (1 + n - skip).min(cols - 1);
            return;
        }
        let mut used;
        if self.msg.n > 0 {
            put(self.scr, cols, r, 0, &self.msg.b[..self.msg.n], if self.merr { A_ERR } else { A_TEXT });
            used = self.msg.n;
        } else {
            let name: &[u8] = match m {
                b'i' => b"-- INSERT --",
                b'R' => b"-- REPLACE --",
                b'v' => b"-- VISUAL --",
                b'V' => b"-- VISUAL LINE --",
                0x16 => b"-- VISUAL BLOCK --",
                _ => b"",
            };
            put(self.scr, cols, r, 0, name, A_MODE);
            used = name.len();
            if self.mac_reg != 0 {
                let rec = [b'r', b'e', b'c', b'o', b'r', b'd', b'i', b'n', b'g', b' ', b'@', self.mac_reg];
                let at = if used > 0 { used + 1 } else { 0 };
                put(self.scr, cols, r, at, &rec, A_MODE);
                used = at + rec.len();
            }
        }
        if cols < 40 || used + 20 > cols {
            return;
        }
        // keys typed so far, then line,column and where in the file
        if self.rec_on && self.rec_n > 0 && m == b'n' {
            let n = self.rec_n.min(10);
            let mut keys = [0u8; 20];
            let mut k = 0;
            for &c in &self.rec[self.rec_n - n..self.rec_n] {
                if c < 32 {
                    keys[k] = b'^';
                    keys[k + 1] = c + 64;
                    k += 2;
                } else {
                    keys[k] = c;
                    k += 1;
                }
            }
            put(self.scr, cols, r, cols - 30, &keys[..k.min(10)], A_TEXT);
        }
        let mut t = Text::new();
        let s = self.ls(self.cur);
        t.num(self.line_no(self.cur)).s(b",").num(self.cur - s + 1);
        let x = self.col(self.cur);
        if x != self.cur - s {
            t.s(b"-").num(x + 1);
        }
        put(self.scr, cols, r, cols - 18, t.get(), A_TEXT);
        let total = self.lines();
        let first = self.line_no(self.top);
        let mut bottom = self.top;
        let mut used_rows = 0;
        while bottom < self.n && used_rows < self.rows - 1 {
            used_rows += self.rows_of(bottom);
            bottom = self.le(bottom) + 1;
        }
        let mut t = Text::new();
        if first == 1 && bottom >= self.n {
            t.s(b"All");
        } else if first == 1 {
            t.s(b"Top");
        } else if bottom >= self.n {
            t.s(b"Bot");
        } else {
            t.num(first * 100 / total).s(b"%");
        }
        put(self.scr, cols, r, cols - 4, t.get(), A_TEXT);
    }

    /// Sends the cells that changed to the window or the terminal.
    fn flush(&mut self) {
        let cols = self.cols;
        if self.full {
            for v in self.old.iter_mut() {
                *v = 0xFFFF;
            }
            if let Some(w) = self.win.as_mut() {
                w.fill(0, 0, self.pw, self.ph, PALETTE[0]);
            }
            self.full = false;
        }
        for row in 0..self.rows {
            let base = row * cols;
            let mut a = 0;
            while a < cols && self.scr[base + a] == self.old[base + a] {
                a += 1;
            }
            if a == cols {
                continue;
            }
            let mut b = cols;
            while self.scr[base + b - 1] == self.old[base + b - 1] {
                b -= 1;
            }
            match self.win.as_mut() {
                None => screen_put(row, a, &self.scr[base + a..base + b]),
                Some(w) => {
                    let mut s = a;
                    while s < b {
                        let attr = (self.scr[base + s] >> 8) as usize;
                        let mut buf = [0u8; MAXC];
                        let mut e = s;
                        while e < b && (self.scr[base + e] >> 8) as usize == attr {
                            buf[e - s] = self.scr[base + e] as u8;
                            e += 1;
                        }
                        w.text((s * 8) as i32, (row * 16) as i32, as_str(&buf[..e - s]), PALETTE[attr & 15], PALETTE[attr >> 4 & 15]);
                        s = e;
                    }
                }
            }
            self.old[base..base + cols].copy_from_slice(&self.scr[base..base + cols]);
        }
        if self.win.is_none() && self.crow != NONE {
            screen_cursor(self.crow, self.ccol);
        }
    }

    // ---- searching -------------------------------------------------------

    fn re_at(&self, p: usize) -> Option<usize> {
        let pat = &self.pat[..self.patn];
        if pat.first() == Some(&b'^') {
            if p != 0 && self.t[p - 1] != b'\n' {
                return None;
            }
            return self.m(pat, 1, p);
        }
        self.m(pat, 0, p)
    }

    /// Matches pat[i..] at text position p; the end of the match.
    fn m(&self, pat: &[u8], i: usize, p: usize) -> Option<usize> {
        if i >= pat.len() {
            return Some(p);
        }
        if pat[i] == b'$' && i + 1 == pat.len() {
            return if self.b(p) == b'\n' { Some(p) } else { None };
        }
        if pat[i] == b'\\' && (pat.get(i + 1) == Some(&b'<') || pat.get(i + 1) == Some(&b'>')) {
            let before = p > 0 && is_word(self.t[p - 1]);
            let here = p < self.n && is_word(self.t[p]);
            let ok = if pat[i + 1] == b'<' { here && !before } else { before && !here };
            return if ok { self.m(pat, i + 2, p) } else { None };
        }
        let j = i + atom_len(pat, i);
        let (min, max, next) = match (pat.get(j), pat.get(j + 1)) {
            (Some(b'*'), _) => (0, NONE, j + 1),
            (Some(b'\\'), Some(b'+')) => (1, NONE, j + 2),
            (Some(b'\\'), Some(b'=')) | (Some(b'\\'), Some(b'?')) => (0, 1, j + 2),
            _ => (1, 1, j),
        };
        let mut k = 0;
        while k < max && p + k < self.n && self.atom(pat, i, self.t[p + k]) {
            k += 1;
        }
        if k < min {
            return None;
        }
        loop {
            if let Some(e) = self.m(pat, next, p + k) {
                return Some(e);
            }
            if k == min {
                return None;
            }
            k -= 1;
        }
    }

    fn atom(&self, pat: &[u8], i: usize, c: u8) -> bool {
        if c == b'\n' {
            return false;
        }
        let eq = |a: u8, b: u8| if self.ic { a.eq_ignore_ascii_case(&b) } else { a == b };
        match pat[i] {
            b'.' => true,
            b'\\' if i + 1 < pat.len() => match pat[i + 1] {
                b's' => is_blank(c),
                b'S' => !is_blank(c),
                b'd' => c.is_ascii_digit(),
                b'D' => !c.is_ascii_digit(),
                b'w' => is_word(c),
                b'W' => !is_word(c),
                b'a' => c.is_ascii_alphabetic(),
                b'l' => c.is_ascii_lowercase(),
                b'u' => c.is_ascii_uppercase(),
                b't' => c == b'\t',
                x => eq(x, c),
            },
            b'[' if atom_len(pat, i) > 1 => {
                let end = i + atom_len(pat, i) - 1;
                let mut j = i + 1;
                let neg = pat[j] == b'^';
                if neg {
                    j += 1;
                }
                let mut hit = false;
                while j < end {
                    let a = pat[j];
                    if j + 2 < end && pat[j + 1] == b'-' {
                        let z = pat[j + 2];
                        let lc = c.to_ascii_lowercase();
                        if (a..=z).contains(&c) || self.ic && (a.to_ascii_lowercase()..=z.to_ascii_lowercase()).contains(&lc) {
                            hit = true;
                        }
                        j += 3;
                    } else {
                        if eq(a, c) {
                            hit = true;
                        }
                        j += 1;
                    }
                }
                hit != neg
            }
            x => eq(x, c),
        }
    }

    /// The next match after (or before) `from`, and whether it wrapped.
    fn find(&self, from: usize, back: bool) -> Option<(usize, bool)> {
        let n = self.n;
        for i in 1..=n {
            let (p, wrapped) = if !back {
                if from + i >= n { (from + i - n, true) } else { (from + i, false) }
            } else if i <= from {
                (from - i, false)
            } else {
                (from + n - i, true)
            };
            if self.re_at(p).is_some() {
                return Some((p, wrapped));
            }
        }
        None
    }

    fn search(&mut self, back: bool, n1: usize) -> Option<usize> {
        if self.patn == 0 {
            self.err(b"No previous search pattern");
            return None;
        }
        self.hl = true;
        let (mut p, mut wrapped) = (self.cur, false);
        for _ in 0..n1 {
            match self.find(p, back) {
                Some((q, w)) => {
                    p = q;
                    wrapped |= w;
                }
                None => {
                    let mut m = Text::new();
                    m.s(b"Pattern not found: ").s(&self.pat[..self.patn]);
                    self.err(m.get());
                    return None;
                }
            }
        }
        if wrapped {
            self.say(if back { b"search hit TOP, continuing at BOTTOM" } else { b"search hit BOTTOM, continuing at TOP" });
        }
        Some(p)
    }

    fn set_pat(&mut self, s: &[u8]) {
        let n = s.len().min(self.pat.len());
        self.pat[..n].copy_from_slice(&s[..n]);
        self.patn = n;
        self.hl = true;
    }

    // ---- motions ---------------------------------------------------------

    fn word_fwd(&self, p: usize, big: bool) -> usize {
        let mut p = p;
        let c = class(self.b(p), big);
        if c != 0 {
            while p < self.n - 1 && class(self.b(p), big) == c {
                p += 1;
            }
        }
        while p < self.n - 1 && class(self.b(p), big) == 0 {
            p += 1;
            if self.t[p - 1] == b'\n' && self.b(p) == b'\n' {
                break; // an empty line counts as a word
            }
        }
        p
    }

    fn word_end(&self, p: usize, big: bool) -> usize {
        let mut p = p + 1;
        while p < self.n - 1 && class(self.b(p), big) == 0 {
            p += 1;
        }
        let c = class(self.b(p), big);
        while c != 0 && p + 1 < self.n - 1 && class(self.b(p + 1), big) == c {
            p += 1;
        }
        p.min(self.n - 1)
    }

    fn word_back(&self, p: usize, big: bool) -> usize {
        if p == 0 {
            return 0;
        }
        let mut p = p - 1;
        while p > 0 && class(self.t[p], big) == 0 {
            if self.t[p] == b'\n' && self.t[p - 1] == b'\n' {
                return p;
            }
            p -= 1;
        }
        let c = class(self.t[p], big);
        while p > 0 && class(self.t[p - 1], big) == c {
            p -= 1;
        }
        p
    }

    fn word_end_back(&self, p: usize, big: bool) -> usize {
        let mut p = p;
        let c = class(self.b(p), big);
        if c != 0 {
            while p > 0 && class(self.t[p - 1], big) == c {
                p -= 1;
            }
        }
        if p == 0 {
            return 0;
        }
        p -= 1;
        while p > 0 && class(self.t[p], big) == 0 {
            if self.t[p] == b'\n' && self.t[p - 1] == b'\n' {
                return p;
            }
            p -= 1;
        }
        p
    }

    fn para(&self, p: usize, fwd: bool) -> usize {
        let step = |q: usize| if fwd { self.next(q) } else { self.prev(q) };
        let end = if fwd { self.n - 1 } else { 0 };
        let mut q = self.ls(p);
        while self.empty(q) {
            match step(q) {
                Some(x) => q = x,
                None => return end,
            }
        }
        loop {
            match step(q) {
                Some(x) => {
                    q = x;
                    if self.empty(q) {
                        return q;
                    }
                }
                None => return if fwd { end } else { 0 },
            }
        }
    }

    fn find_char(&self, k: u8, c: u8, n1: usize, again: bool) -> Option<(usize, Kind)> {
        let (s, e) = (self.ls(self.cur), self.le(self.cur));
        let mut at = self.cur;
        if k == b'f' || k == b't' {
            if again && k == b't' && at + 1 < e && self.t[at + 1] == c {
                at += 1;
            }
            for _ in 0..n1 {
                let mut q = at + 1;
                while q < e && self.t[q] != c {
                    q += 1;
                }
                if q >= e {
                    return None;
                }
                at = q;
            }
            Some((if k == b't' { at - 1 } else { at }, Kind::Incl))
        } else {
            if again && k == b'T' && at > s + 1 && self.t[at - 1] == c {
                at -= 1;
            }
            for _ in 0..n1 {
                if at == s {
                    return None;
                }
                let mut q = at - 1;
                while self.t[q] != c {
                    if q == s {
                        return None;
                    }
                    q -= 1;
                }
                at = q;
            }
            Some((if k == b'T' { at + 1 } else { at }, Kind::Excl))
        }
    }

    fn match_bracket(&self) -> Option<usize> {
        let e = self.le(self.cur);
        let mut p = self.cur;
        while p < e && !b"()[]{}".contains(&self.t[p]) {
            p += 1;
        }
        if p >= e {
            return None;
        }
        let c = self.t[p];
        let (open, close, fwd) = match c {
            b'(' | b')' => (b'(', b')', c == b'('),
            b'[' | b']' => (b'[', b']', c == b'['),
            _ => (b'{', b'}', c == b'{'),
        };
        let mut depth = 0usize;
        let mut q = p;
        loop {
            let ch = self.t[q];
            if ch == if fwd { open } else { close } {
                depth += 1;
            } else if ch == if fwd { close } else { open } {
                depth -= 1;
                if depth == 0 {
                    return Some(q);
                }
            }
            if fwd {
                q += 1;
                if q >= self.n {
                    return None;
                }
            } else {
                if q == 0 {
                    return None;
                }
                q -= 1;
            }
        }
    }

    fn down(&self, s: usize, k: usize) -> Option<usize> {
        let mut p = self.ls(s);
        for i in 0..k {
            match self.next(p) {
                Some(q) => p = q,
                None if i == 0 => return None,
                None => break,
            }
        }
        Some(p)
    }

    fn up(&self, s: usize, k: usize) -> Option<usize> {
        let mut p = self.ls(s);
        for i in 0..k {
            match self.prev(p) {
                Some(q) => p = q,
                None if i == 0 => return None,
                None => break,
            }
        }
        Some(p)
    }

    fn mark(&self, c: u32) -> Option<usize> {
        let i = match c as u8 {
            b'a'..=b'z' => (c - 97) as usize,
            b'<' => 26,
            b'>' => 27,
            b'\'' | b'`' => 28,
            _ => return None,
        };
        let p = self.marks[i];
        if p == NONE || p >= self.n { None } else { Some(p) }
    }

    fn visible_lines(&self) -> (usize, usize) {
        let (mut p, mut used, mut count) = (self.top, 0, 0);
        while p < self.n && used + self.rows_of(p) <= self.text_rows() {
            used += self.rows_of(p);
            count += 1;
            p = self.le(p) + 1;
        }
        (self.top, count.max(1))
    }

    /// Where a motion key goes from the cursor. `op` is the operator
    /// waiting for it, or 0. Returns the target and how a range to it works.
    fn motion(&mut self, k: u32, g: bool, count: usize, has: bool, op: u8) -> Option<(usize, Kind)> {
        let k = match k {
            K_LEFT | BS => b'h' as u32,
            K_RIGHT => b'l' as u32,
            K_UP => b'k' as u32,
            K_DOWN => b'j' as u32,
            K_HOME => b'0' as u32,
            K_END => b'$' as u32,
            ENTER | 13 => b'+' as u32,
            x => x,
        };
        if k >= 128 {
            return None;
        }
        let c = k as u8;
        let n1 = count.max(1);
        let cur = self.cur;
        let s = self.ls(cur);
        self.vert = false;
        if g {
            return match c {
                b'g' => {
                    let p = if has { self.line_at(n1) } else { 0 };
                    self.marks[28] = cur;
                    Some((self.first_nb(p), Kind::Line))
                }
                b'e' | b'E' => {
                    let mut p = cur;
                    for _ in 0..n1 {
                        p = self.word_end_back(p, c == b'E');
                    }
                    if p == cur { None } else { Some((p, Kind::Incl)) }
                }
                b'_' => {
                    let p = self.down(cur, n1 - 1).unwrap_or(s);
                    let e = self.le(p);
                    let mut q = e;
                    while q > p && is_blank(self.t[q - 1]) {
                        q -= 1;
                    }
                    Some((if q > p { q - 1 } else { p }, Kind::Incl))
                }
                b'*' | b'#' => self.star(c == b'#', false, n1),
                _ => None,
            };
        }
        Some(match c {
            b'h' => {
                if cur == s {
                    return None;
                }
                (cur.saturating_sub(n1).max(s), Kind::Excl)
            }
            b'l' | b' ' => {
                let e = self.le(cur);
                let lim = if op != 0 { e } else if e > s { e - 1 } else { s };
                if cur >= lim {
                    return None;
                }
                ((cur + n1).min(lim), Kind::Excl)
            }
            b'0' => (s, Kind::Excl),
            b'^' => (self.first_nb(s), Kind::Excl),
            b'$' => {
                let p = if n1 > 1 { self.down(cur, n1 - 1)? } else { s };
                let e = self.le(p);
                if e == p { (e, Kind::Excl) } else { (e - 1, Kind::Incl) }
            }
            b'|' => (self.at_col(s, n1 - 1, false), Kind::Excl),
            b'j' | 0x0E => {
                self.vert = true;
                let p = self.down(cur, n1)?;
                (self.at_col(p, self.want, false), Kind::Line)
            }
            b'k' | 0x10 => {
                self.vert = true;
                let p = self.up(cur, n1)?;
                (self.at_col(p, self.want, false), Kind::Line)
            }
            b'+' => (self.first_nb(self.down(cur, n1)?), Kind::Line),
            b'-' => (self.first_nb(self.up(cur, n1)?), Kind::Line),
            b'_' => (self.first_nb(self.down(cur, n1 - 1).unwrap_or(s)), Kind::Line),
            b'G' => {
                let p = if has { self.line_at(n1) } else { self.ls(self.n - 1) };
                self.marks[28] = cur;
                (self.first_nb(p), Kind::Line)
            }
            b'w' | b'W' => {
                let big = c == b'W';
                if op == b'c' && class(self.b(cur), big) != 0 {
                    // cw on a word changes to its end, like ce
                    let mut p = cur;
                    for i in 0..n1 {
                        if i == 0 && class(self.b(p + 1), big) != class(self.b(p), big) {
                            continue;
                        }
                        p = self.word_end(p, big);
                    }
                    (p, Kind::Incl)
                } else {
                    let mut p = cur;
                    for _ in 0..n1 {
                        p = self.word_fwd(p, big);
                    }
                    if op != 0 && p > self.le(cur) {
                        // the last word of a line: stop at the end of that line
                        let start = self.ls(p);
                        if self.first_nb(start) >= p && start > 0 {
                            p = start - 1;
                        }
                    }
                    if p == cur {
                        return None;
                    }
                    (p, Kind::Excl)
                }
            }
            b'e' | b'E' => {
                let mut p = cur;
                for _ in 0..n1 {
                    p = self.word_end(p, c == b'E');
                }
                if p == cur {
                    return None;
                }
                (p, Kind::Incl)
            }
            b'b' | b'B' => {
                let mut p = cur;
                for _ in 0..n1 {
                    p = self.word_back(p, c == b'B');
                }
                if p == cur {
                    return None;
                }
                (p, Kind::Excl)
            }
            b'f' | b't' | b'F' | b'T' => {
                let ch = self.key();
                if ch == ESC || ch == 3 || ch >= 0x100 {
                    return None;
                }
                self.fkind = c;
                self.fch = ch as u8;
                self.find_char(c, ch as u8, n1, false)?
            }
            b';' | b',' => {
                if self.fkind == 0 {
                    return None;
                }
                let k = if c == b',' {
                    match self.fkind {
                        b'f' => b'F',
                        b'F' => b'f',
                        b't' => b'T',
                        _ => b't',
                    }
                } else {
                    self.fkind
                };
                self.find_char(k, self.fch, n1, true)?
            }
            b'%' => {
                self.marks[28] = cur;
                if has {
                    let line = (n1 * self.lines() + 99) / 100;
                    (self.first_nb(self.line_at(line)), Kind::Line)
                } else {
                    (self.match_bracket()?, Kind::Incl)
                }
            }
            b'}' | b'{' => {
                let mut p = cur;
                for _ in 0..n1 {
                    p = self.para(p, c == b'}');
                }
                self.marks[28] = cur;
                (p, Kind::Excl)
            }
            b'H' | b'M' | b'L' => {
                let (top, count) = self.visible_lines();
                let k = match c {
                    b'H' => (n1 - 1).min(count - 1),
                    b'M' => (count - 1) / 2,
                    _ => count - 1 - (n1 - 1).min(count - 1),
                };
                let p = if k == 0 { top } else { self.down(top, k).unwrap_or(top) };
                self.marks[28] = cur;
                (self.first_nb(p), Kind::Line)
            }
            b'n' | b'N' => {
                let back = self.back != (c == b'N');
                self.marks[28] = cur;
                (self.search(back, n1)?, Kind::Excl)
            }
            b'*' | b'#' => self.star(c == b'#', true, n1)?,
            b'/' | b'?' => {
                self.cmd_n = 0;
                if !self.prompt(c) {
                    return None;
                }
                if self.cmd_n > 0 {
                    let cmd = self.cmd;
                    self.set_pat(&cmd[..self.cmd_n]);
                }
                self.back = c == b'?';
                self.marks[28] = cur;
                (self.search(self.back, n1)?, Kind::Excl)
            }
            b'\'' | b'`' => {
                let m = self.key();
                let p = self.mark(m)?;
                self.marks[28] = cur;
                if c == b'\'' { (self.first_nb(self.ls(p)), Kind::Line) } else { (p, Kind::Excl) }
            }
            _ => return None,
        })
    }

    /// * and #: search for the word under the cursor.
    fn star(&mut self, back: bool, whole: bool, n1: usize) -> Option<(usize, Kind)> {
        let (s, e) = (self.ls(self.cur), self.le(self.cur));
        let mut a = self.cur;
        while a < e && !is_word(self.t[a]) {
            a += 1;
        }
        if a >= e {
            self.err(b"No word under the cursor");
            return None;
        }
        while a > s && is_word(self.t[a - 1]) {
            a -= 1;
        }
        let mut b = a;
        while b < e && is_word(self.t[b]) {
            b += 1;
        }
        let mut p = Text::new();
        if whole {
            p.s(b"\\<");
        }
        p.s(&self.t[a..b]);
        if whole {
            p.s(b"\\>");
        }
        self.set_pat(&p.b[..p.n]);
        self.back = back;
        self.marks[28] = self.cur;
        self.cur = a; // so the word itself is skipped
        let r = self.search(back, n1);
        self.cur = self.marks[28];
        Some((r?, Kind::Excl))
    }

    // ---- text objects ----------------------------------------------------

    fn object(&mut self, ia: u32, k: u32, n1: usize) -> Option<(usize, usize, Kind)> {
        let inner = ia == b'i' as u32;
        let cur = self.cur;
        let (s, e) = (self.ls(cur), self.le(cur));
        match k as u8 {
            b'w' | b'W' => {
                let big = k == b'W' as u32;
                let c = class(self.b(cur), big);
                let mut a = cur;
                let mut b = cur;
                for i in 0..n1 {
                    if b >= e {
                        break;
                    }
                    let c = if i == 0 { c } else { class(self.t[b], big) };
                    if i == 0 {
                        while a > s && class(self.t[a - 1], big) == c {
                            a -= 1;
                        }
                    }
                    while b < e && class(self.t[b], big) == c {
                        b += 1;
                    }
                    if !inner {
                        if c != 0 {
                            let mut z = b;
                            while z < e && is_blank(self.t[z]) {
                                z += 1;
                            }
                            if z > b {
                                b = z;
                            } else if i == 0 {
                                while a > s && is_blank(self.t[a - 1]) {
                                    a -= 1;
                                }
                            }
                        } else {
                            let cc = class(self.b(b), big);
                            while b < e && cc != 0 && class(self.t[b], big) == cc {
                                b += 1;
                            }
                        }
                    }
                }
                Some((a, b, Kind::Excl))
            }
            b'"' | b'\'' | b'`' => {
                let q = k as u8;
                let (mut open, mut p, mut pair) = (NONE, s, None);
                while p < e {
                    if self.t[p] == q && (p == s || self.t[p - 1] != b'\\') {
                        if open == NONE {
                            open = p;
                        } else {
                            if p >= cur {
                                pair = Some((open, p));
                                break;
                            }
                            open = NONE;
                        }
                    }
                    p += 1;
                }
                let (o, c) = pair?;
                if inner {
                    Some((o + 1, c, Kind::Excl))
                } else {
                    let mut b = c + 1;
                    while b < e && is_blank(self.t[b]) {
                        b += 1;
                    }
                    Some((o, b, Kind::Excl))
                }
            }
            b'(' | b')' | b'b' => self.bracket_obj(b'(', b')', inner, n1),
            b'{' | b'}' | b'B' => self.bracket_obj(b'{', b'}', inner, n1),
            b'[' | b']' => self.bracket_obj(b'[', b']', inner, n1),
            b'<' | b'>' => self.bracket_obj(b'<', b'>', inner, n1),
            b'p' => {
                let blank = self.empty(s);
                let mut a = s;
                while let Some(q) = self.prev(a) {
                    if self.empty(q) != blank {
                        break;
                    }
                    a = q;
                }
                let mut z = s;
                while let Some(q) = self.next(z) {
                    if self.empty(q) != blank {
                        break;
                    }
                    z = q;
                }
                if !inner && !blank {
                    while let Some(q) = self.next(z) {
                        if !self.empty(q) {
                            break;
                        }
                        z = q;
                    }
                }
                Some((a, z, Kind::Line))
            }
            _ => None,
        }
    }

    fn bracket_obj(&self, open: u8, close: u8, inner: bool, n1: usize) -> Option<(usize, usize, Kind)> {
        let mut need = n1;
        let mut o = NONE;
        let mut q = self.cur as isize;
        if self.b(self.cur) == open {
            need -= 1;
            if need == 0 {
                o = self.cur;
            }
            q -= 1;
        } else if self.b(self.cur) == close {
            q -= 1;
        }
        let mut depth = 0;
        while o == NONE && q >= 0 {
            let c = self.t[q as usize];
            if c == close {
                depth += 1;
            } else if c == open {
                if depth == 0 {
                    need -= 1;
                    if need == 0 {
                        o = q as usize;
                    }
                } else {
                    depth -= 1;
                }
            }
            q -= 1;
        }
        if o == NONE {
            return None;
        }
        let (mut d, mut z) = (0, o + 1);
        loop {
            if z >= self.n {
                return None;
            }
            let c = self.t[z];
            if c == open {
                d += 1;
            } else if c == close {
                if d == 0 {
                    break;
                }
                d -= 1;
            }
            z += 1;
        }
        if !inner {
            return Some((o, z + 1, Kind::Excl));
        }
        let mut a = o + 1;
        let mut b = z;
        if self.b(a) == b'\n' {
            a += 1; // brackets on lines of their own stay where they are
        }
        let lsb = self.ls(b);
        if lsb > a && (lsb..b).all(|i| is_blank(self.t[i])) {
            b = lsb;
        }
        Some((a.min(b), b, Kind::Excl))
    }

    // ---- changing text ---------------------------------------------------

    /// Runs operator `op` on [a, b) (or the lines from a to b for Line).
    /// `g` marks the case operators g~ gu gU; `times` is how far > and < go.
    fn apply(&mut self, op: u8, g: bool, reg: u32, a: usize, b: usize, kind: Kind, times: usize) {
        let line = kind == Kind::Line;
        let (a, b) = if line { (self.ls(a), self.le(b) + 1) } else { (a, b.min(self.n)) };
        if a >= b && !line {
            return;
        }
        let lines = self.t[a..b].iter().filter(|&&c| c == b'\n').count();
        let store = if line { Kind::Line } else { Kind::Excl };
        if g {
            for p in a..b {
                let c = self.t[p];
                let d = match op {
                    b'u' => c.to_ascii_lowercase(),
                    b'U' => c.to_ascii_uppercase(),
                    _ if c.is_ascii_lowercase() => c.to_ascii_uppercase(),
                    _ => c.to_ascii_lowercase(),
                };
                self.set(p, d);
            }
            self.cur = a;
            self.fix_normal();
            return;
        }
        match op {
            b'y' => {
                self.yank(reg, a, b, store, true);
                if !line || a < self.ls(self.cur) {
                    self.cur = a;
                }
                if lines > 2 {
                    let mut m = Text::new();
                    m.num(lines).s(b" lines yanked");
                    self.say(m.get());
                }
            }
            b'd' => {
                self.yank(reg, a, b, store, false);
                self.del(a, b);
                self.cur = if line { self.first_nb(self.ls(a.min(self.n - 1))) } else { a };
                if lines > 2 {
                    let mut m = Text::new();
                    m.num(lines).s(b" fewer lines");
                    self.say(m.get());
                }
            }
            b'c' => {
                if line {
                    let ind = if self.ai { self.first_nb(a) - a } else { 0 };
                    self.yank(reg, a, b, store, false);
                    self.del(a + ind, b - 1);
                    self.cur = a + ind;
                } else {
                    self.yank(reg, a, b, store, false);
                    self.del(a, b);
                    self.cur = a;
                }
                self.insert(1, b'i');
                return;
            }
            b'<' | b'>' => {
                self.shift(a, b, op == b'>', times);
                self.cur = self.first_nb(self.ls(a));
            }
            _ => {}
        }
        self.fix_normal();
    }

    fn shift(&mut self, a: usize, b: usize, right: bool, times: usize) {
        let amount = self.ts * times;
        let (mut s, mut end) = (a, b);
        while s < end && s < self.n {
            let e = self.le(s);
            if e > s {
                if right {
                    if self.et {
                        self.spaces(s, amount);
                        end += amount;
                    } else {
                        let tabs = amount / self.ts;
                        for _ in 0..tabs {
                            self.ins(s, b"\t");
                        }
                        end += tabs;
                    }
                } else {
                    let (mut p, mut w) = (s, 0);
                    while p < e && is_blank(self.t[p]) && w < amount {
                        w += self.cw(self.t[p], w);
                        p += 1;
                    }
                    self.del(s, p);
                    end -= p - s;
                }
            }
            s = self.le(s) + 1;
        }
    }

    fn operator(&mut self, op: u8, g: bool, reg: u32, count1: usize) {
        let mut count2 = 0;
        let mut k = self.key();
        while (k >= b'1' as u32 && k <= b'9' as u32) || (k == b'0' as u32 && count2 > 0) {
            count2 = (count2 * 10 + (k - 48) as usize).min(99999);
            k = self.key();
        }
        let has = count1 > 0 || count2 > 0;
        let total = count1.max(1) * count2.max(1);
        let mut dbl = k == op as u32;
        let mut gk = false;
        if !dbl && k == b'g' as u32 {
            k = self.key();
            if g && k == op as u32 {
                dbl = true;
            } else {
                gk = true;
            }
        }
        if dbl {
            let s = self.ls(self.cur);
            let z = if total > 1 { self.down(s, total - 1).unwrap_or(s) } else { s };
            self.apply(op, g, reg, s, z, Kind::Line, 1);
            return;
        }
        if !gk && (k == b'i' as u32 || k == b'a' as u32) {
            let k2 = self.key();
            match self.object(k, k2, total) {
                Some((a, b, kind)) => self.apply(op, g, reg, a, b, kind, 1),
                None => self.feed_n = 0,
            }
            return;
        }
        let cur = self.cur;
        match self.motion(k, gk, total, has, op) {
            Some((p, kind)) => {
                let (a, z) = (cur.min(p), cur.max(p));
                match kind {
                    Kind::Line => self.apply(op, g, reg, a, z, Kind::Line, 1),
                    Kind::Incl => self.apply(op, g, reg, a, z + 1, Kind::Excl, 1),
                    _ => self.apply(op, g, reg, a, z, Kind::Excl, 1),
                }
            }
            None => self.feed_n = 0,
        }
    }

    fn open_line(&mut self, above: bool) {
        let s = self.ls(self.cur);
        let ind = if self.ai { self.first_nb(s) - s } else { 0 };
        let at = if above { s } else { self.le(self.cur) + 1 };
        if !self.ins(at, b"\n") {
            return;
        }
        let src = if above { s + 1 } else { s };
        self.dup(src, src + ind, at);
        self.cur = at + ind;
    }

    fn typed(&mut self, c: u8) {
        if self.mode == b'R' as u32 && self.b(self.cur) != b'\n' {
            self.set(self.cur, c);
        } else if !self.ins(self.cur, &[c]) {
            return;
        }
        self.cur += 1;
    }

    /// Insert (or Replace) mode until Esc. A count repeats what was typed.
    fn insert(&mut self, count: usize, kind: u8) {
        self.mode = kind as u32;
        self.did = true;
        let (mut start, mut ok) = (self.cur, true);
        loop {
            let k = self.key();
            match k {
                ESC | 3 => break,
                ENTER | 13 => {
                    let s0 = self.ls(self.cur);
                    let ind = if self.ai { (self.first_nb(s0) - s0).min(self.cur - s0) } else { 0 };
                    let at = self.cur;
                    if self.ins(at, b"\n") {
                        self.dup(s0, s0 + ind, at + 1);
                        self.cur = at + 1 + ind;
                    }
                }
                BS => {
                    if self.cur > 0 {
                        self.del(self.cur - 1, self.cur);
                        self.cur -= 1;
                        start = start.min(self.cur);
                    }
                }
                K_DEL => {
                    if self.cur + 1 < self.n {
                        self.del(self.cur, self.cur + 1);
                    }
                }
                0x17 => {
                    // Ctrl+W: the word before the cursor
                    let s = self.ls(self.cur);
                    let mut p = self.cur;
                    while p > s && is_blank(self.t[p - 1]) {
                        p -= 1;
                    }
                    if p > s {
                        let c = class(self.t[p - 1], false);
                        while p > s && class(self.t[p - 1], false) == c {
                            p -= 1;
                        }
                    }
                    self.del(p, self.cur);
                    self.cur = p;
                    start = start.min(p);
                }
                0x15 => {
                    let s = self.ls(self.cur);
                    self.del(s, self.cur);
                    self.cur = s;
                    start = start.min(s);
                }
                9 => {
                    if self.et {
                        let x = self.col(self.cur);
                        let w = self.ts - x % self.ts;
                        if self.spaces(self.cur, w) {
                            self.cur += w;
                        }
                    } else {
                        self.typed(b'\t');
                    }
                }
                0x12 => {
                    // Ctrl+R x: insert a register
                    let r = self.key();
                    if let Some(g) = self.reg_of(r) {
                        let src = self.reg_text(g);
                        if self.ins(self.cur, src) {
                            self.cur += src.len();
                        }
                    }
                }
                K_LEFT | K_RIGHT | K_UP | K_DOWN | K_HOME | K_END | K_CLICK => {
                    ok = false;
                    match k {
                        K_LEFT if self.cur > self.ls(self.cur) => self.cur -= 1,
                        K_RIGHT if self.b(self.cur) != b'\n' => self.cur += 1,
                        K_UP | K_DOWN => {
                            let x = self.col(self.cur);
                            let p = if k == K_UP { self.up(self.cur, 1) } else { self.down(self.cur, 1) };
                            if let Some(p) = p {
                                self.cur = self.at_col(p, x, true);
                            }
                        }
                        K_HOME => self.cur = self.ls(self.cur),
                        K_END => self.cur = self.le(self.cur),
                        K_CLICK => self.cur = self.mpos,
                        _ => {}
                    }
                }
                _ if (32..127).contains(&k) => self.typed(k as u8),
                _ => {}
            }
        }
        if count > 1 && ok && self.cur > start {
            let len = self.cur - start;
            for _ in 1..count {
                if !self.dup(start, start + len, self.cur) {
                    break;
                }
                self.cur += len;
            }
        }
        self.ins_end = self.cur;
        if self.cur > self.ls(self.cur) {
            self.cur -= 1;
        }
        self.mode = b'n' as u32;
        self.fix_normal();
        self.set_want();
    }

    fn paste(&mut self, reg: u32, before: bool, n1: usize) {
        let g = match self.reg_of(reg) {
            Some(g) => g,
            None => {
                self.err(b"Nothing in that register");
                return;
            }
        };
        let src = self.reg_text(g);
        match g.kind {
            Kind::Line => {
                let at = if before { self.ls(self.cur) } else { self.le(self.cur) + 1 };
                for _ in 0..n1 {
                    if !self.ins(at, src) {
                        break;
                    }
                }
                self.cur = self.first_nb(at);
            }
            Kind::Block => self.paste_block(src, before, n1),
            _ => {
                let at = if before || self.b(self.cur) == b'\n' { self.cur } else { self.cur + 1 };
                let mut k = 0;
                for _ in 0..n1 {
                    if !self.ins(at + k, src) {
                        break;
                    }
                    k += src.len();
                }
                self.cur = if src.contains(&b'\n') { at } else { (at + k).saturating_sub(1).max(at) };
            }
        }
        self.fix_normal();
        self.set_want();
    }

    fn paste_block(&mut self, src: &[u8], before: bool, n1: usize) {
        let x = self.col(self.cur);
        let col = if before || self.b(self.cur) == b'\n' { x } else { x + self.cw(self.t[self.cur], x) };
        let mut s = self.ls(self.cur);
        let mut first = NONE;
        for piece in src.split(|&c| c == b'\n') {
            if s == NONE {
                let at = self.n;
                if !self.ins(at, b"\n") {
                    break;
                }
                s = at;
            }
            let p = match self.col_pos(s, col, true) {
                Some(p) => p,
                None => break,
            };
            for _ in 0..n1 {
                self.ins(p, piece);
            }
            if first == NONE {
                first = p;
            }
            s = self.next(s).unwrap_or(NONE);
        }
        if first != NONE {
            self.cur = first;
        }
    }

    fn join(&mut self, count: usize, spaces: bool) {
        let mut done = 0;
        for _ in 1..count.max(2) {
            let e = self.le(self.cur);
            if e + 1 >= self.n {
                break;
            }
            let mut p = e + 1;
            if spaces {
                while is_blank(self.b(p)) {
                    p += 1;
                }
            }
            self.del(e, p);
            if spaces {
                let next = self.b(e);
                let s = self.ls(e);
                if next != b'\n' && next != b')' && e > s && !is_blank(self.t[e - 1]) {
                    self.ins(e, b" ");
                }
            }
            self.cur = e;
            done += 1;
        }
        if done == 0 {
            self.feed_n = 0;
        }
        self.fix_normal();
    }

    fn increment(&mut self, delta: i64) {
        let (s, e) = (self.ls(self.cur), self.le(self.cur));
        let mut p = self.cur;
        if self.b(p).is_ascii_digit() {
            while p > s && self.t[p - 1].is_ascii_digit() {
                p -= 1;
            }
        } else {
            while p < e && !self.t[p].is_ascii_digit() {
                p += 1;
            }
            if p >= e {
                self.feed_n = 0;
                return;
            }
        }
        let neg = p > s && self.t[p - 1] == b'-';
        let a = if neg { p - 1 } else { p };
        let (mut z, mut v) = (p, 0i64);
        while z < e && self.t[z].is_ascii_digit() {
            v = v.saturating_mul(10).saturating_add((self.t[z] - b'0') as i64);
            z += 1;
        }
        if neg {
            v = -v;
        }
        let mut d = [0u8; 20];
        let text = num_text(v.saturating_add(delta), &mut d).as_bytes();
        self.del(a, z);
        self.ins(a, text);
        self.cur = a + text.len() - 1;
    }

    // ---- visual mode -----------------------------------------------------

    /// The display columns of a block selection, and whether it runs to
    /// the ends of the lines ($).
    fn block_cols(&self) -> (usize, usize, bool) {
        let (x1, x2) = (self.col(self.vstart), self.col(self.cur));
        let e1 = x1 + self.cw(self.b(self.vstart), x1) - 1;
        let e2 = x2 + self.cw(self.b(self.cur), x2) - 1;
        (x1.min(x2), e1.max(e2), self.want == NONE)
    }

    fn piece(&self, s: usize, c1: usize, c2: usize, eol: bool) -> (usize, usize) {
        let e = self.le(s);
        let (mut x, mut p) = (0, s);
        while p < e {
            let w = self.cw(self.t[p], x);
            if x + w > c1 {
                break;
            }
            x += w;
            p += 1;
        }
        let a = p;
        while p < e && (eol || x <= c2) {
            x += self.cw(self.t[p], x);
            p += 1;
        }
        (a, p)
    }

    /// Leaves visual mode, remembering the selection for gv and '< '>.
    fn vend(&mut self) {
        self.lastv = (self.mode, self.vstart, self.cur);
        self.marks[26] = self.vstart.min(self.cur);
        self.marks[27] = self.vstart.max(self.cur);
        self.mode = b'n' as u32;
    }

    fn visual(&mut self, vm: u8, sel: Option<(usize, usize)>) {
        self.mode = vm as u32;
        match sel {
            Some((a, c)) => {
                self.vstart = a.min(self.n - 1);
                self.cur = c.min(self.n - 1);
            }
            None => self.vstart = self.cur,
        }
        loop {
            let (mut reg, mut count) = (0u32, 0usize);
            let mut k = self.key();
            loop {
                if k == b'"' as u32 {
                    reg = self.key();
                    k = self.key();
                } else if (k >= b'1' as u32 && k <= b'9' as u32) || (k == b'0' as u32 && count > 0) {
                    count = (count * 10 + (k - 48) as usize).min(99999);
                    k = self.key();
                } else {
                    break;
                }
            }
            let n1 = count.max(1);
            let mode = self.mode as u8;
            let block = mode == 0x16;
            let (a, z) = (self.vstart.min(self.cur), self.vstart.max(self.cur));
            let c = if k < 128 { k as u8 } else { 0 };
            match k {
                ESC | 3 => break,
                K_CLICK => {
                    self.vend();
                    self.cur = self.mpos;
                    self.fix_normal();
                    return;
                }
                K_DRAG => {
                    self.cur = self.mpos;
                    continue;
                }
                K_DEL => {
                    self.vop(b'd', false, reg, n1, false);
                    return;
                }
                _ => {}
            }
            match c {
                b'v' | b'V' | 0x16 => {
                    if c == mode {
                        break;
                    }
                    self.mode = c as u32;
                }
                b'o' | b'O' => core::mem::swap(&mut self.vstart, &mut self.cur),
                b'd' | b'x' | b'y' | b'c' | b's' | b'<' | b'>' | b'~' | b'u' | b'U' => {
                    let (op, g) = match c {
                        b'x' => (b'd', false),
                        b's' => (b'c', false),
                        b'~' | b'u' | b'U' => (c, true),
                        _ => (c, false),
                    };
                    self.vop(op, g, reg, n1, false);
                    return;
                }
                b'X' | b'D' | b'Y' | b'C' | b'S' | b'R' => {
                    let op = match c {
                        b'Y' => b'y',
                        b'C' | b'S' | b'R' => b'c',
                        _ => b'd',
                    };
                    if block && (c == b'D' || c == b'C') {
                        self.want = NONE;
                        self.vop(op, false, reg, n1, false);
                    } else {
                        self.vop(op, false, reg, n1, true);
                    }
                    return;
                }
                b'J' => {
                    let lines = self.line_no(z) - self.line_no(a) + 1;
                    self.vend();
                    self.cur = a;
                    self.join(lines, true);
                    return;
                }
                b'r' => {
                    let r = self.key();
                    if r < 32 || r >= 127 {
                        break;
                    }
                    let vm = self.mode as u8;
                    self.vend();
                    let (from, to) = if vm == b'V' { (self.ls(a), self.le(z)) } else { (a, z + 1) };
                    if vm == 0x16 {
                        self.vstart = self.lastv.1;
                        self.cur = self.lastv.2;
                        self.block_each(|ed, p, q| {
                            for i in p..q {
                                ed.set(i, r as u8);
                            }
                        });
                    } else {
                        for i in from..to.min(self.n) {
                            if self.t[i] != b'\n' {
                                self.set(i, r as u8);
                            }
                        }
                    }
                    self.cur = a;
                    self.fix_normal();
                    return;
                }
                b'p' | b'P' => {
                    let g = match self.reg_of(reg) {
                        Some(g) => g,
                        None => {
                            self.err(b"Nothing in that register");
                            break;
                        }
                    };
                    let vm = self.mode as u8;
                    self.vend();
                    if vm == b'V' {
                        let (s, e) = (self.ls(a), self.le(z) + 1);
                        self.del(s, e);
                        if g.kind == Kind::Line {
                            if s >= self.n {
                                self.cur = self.ls(self.n - 1);
                                self.paste(reg, false, n1);
                            } else {
                                self.cur = s.min(self.n - 1);
                                self.paste(reg, true, n1);
                            }
                        } else {
                            self.ins(s, b"\n");
                            self.cur = s;
                            self.paste(reg, true, n1);
                        }
                    } else {
                        self.del(a, (z + 1).min(self.n));
                        self.cur = a.min(self.n - 1);
                        if g.kind == Kind::Line {
                            self.ins(a, b"\n");
                            self.cur = a + 1;
                            self.paste(reg, true, n1);
                        } else {
                            self.paste(reg, true, n1);
                        }
                    }
                    return;
                }
                b':' => {
                    self.vend();
                    self.ex_cmd(0, b"'<,'>");
                    return;
                }
                b'I' | b'A' => {
                    let vm = self.mode as u8;
                    if vm == 0x16 {
                        let (c1, c2, eol) = self.block_cols();
                        let first = self.ls(a);
                        let lines = self.line_no(z) - self.line_no(a) + 1;
                        self.vend();
                        if c == b'I' {
                            self.block_insert(first, lines, c1, false);
                        } else if eol {
                            self.block_insert(first, lines, NONE, true);
                        } else {
                            self.block_insert(first, lines, c2 + 1, true);
                        }
                    } else {
                        self.vend();
                        if c == b'I' {
                            self.cur = if vm == b'V' { self.first_nb(self.ls(a)) } else { a };
                        } else {
                            self.cur = if vm == b'V' { self.le(z) } else { (z + 1).min(self.le(z)) };
                        }
                        self.insert(1, b'i');
                    }
                    return;
                }
                b'i' | b'a' => {
                    let k2 = self.key();
                    if let Some((p, q, kind)) = self.object(k, k2, n1) {
                        if kind == Kind::Line {
                            self.mode = b'V' as u32;
                            self.vstart = p;
                            self.cur = q;
                        } else {
                            if self.vstart == self.cur {
                                self.vstart = p;
                            } else {
                                self.vstart = self.vstart.min(p);
                            }
                            self.cur = if q > p { q - 1 } else { p };
                        }
                    }
                }
                b'g' => {
                    let k2 = self.key();
                    match k2 as u8 {
                        b'J' => {
                            let lines = self.line_no(z) - self.line_no(a) + 1;
                            self.vend();
                            self.cur = a;
                            self.join(lines, false);
                            return;
                        }
                        b'~' | b'u' | b'U' => {
                            self.vop(k2 as u8, true, reg, n1, false);
                            return;
                        }
                        _ => {
                            if let Some((p, _)) = self.motion(k2, true, count, count > 0, 0) {
                                self.cur = p;
                            }
                        }
                    }
                }
                b'$' => {
                    self.cur = self.le(self.cur);
                    self.want = NONE;
                }
                _ => match self.motion(k, false, count, count > 0, 0) {
                    Some((p, _)) => {
                        self.cur = p;
                        if !self.vert {
                            self.set_want();
                        }
                    }
                    None => self.feed_n = 0,
                },
            }
        }
        self.vend();
        self.fix_normal();
    }

    /// Calls f(ed, start, end) for the selected part of each line of a block.
    fn block_each(&mut self, mut f: impl FnMut(&mut Ed, usize, usize)) {
        let (c1, c2, eol) = self.block_cols();
        let (a, z) = (self.vstart.min(self.cur), self.vstart.max(self.cur));
        let lines = self.line_no(z) - self.line_no(a) + 1;
        let mut s = self.ls(a);
        for _ in 0..lines {
            let (p, q) = self.piece(s, c1, c2, eol);
            f(self, p, q);
            match self.next(s) {
                Some(x) => s = x,
                None => break,
            }
        }
    }

    /// An operator on the visual selection.
    fn vop(&mut self, op: u8, g: bool, reg: u32, n1: usize, force_line: bool) {
        let vm = self.mode as u8;
        let (a, z) = (self.vstart.min(self.cur), self.vstart.max(self.cur));
        if vm == 0x16 && !force_line {
            self.block_op(op, g, reg, n1);
            return;
        }
        self.vend();
        let times = if op == b'<' || op == b'>' { n1 } else { 1 };
        if vm == b'V' || force_line {
            self.apply(op, g, reg, a, z, Kind::Line, times);
        } else {
            self.apply(op, g, reg, a, (z + 1).min(self.n), Kind::Excl, times);
        }
    }

    fn block_op(&mut self, op: u8, g: bool, reg: u32, n1: usize) {
        let (c1, _, _) = self.block_cols();
        let (a, z) = (self.vstart.min(self.cur), self.vstart.max(self.cur));
        let first = self.ls(a);
        let lines = self.line_no(z) - self.line_no(a) + 1;
        if g {
            self.block_each(|ed, p, q| {
                for i in p..q {
                    let c = ed.t[i];
                    let d = match op {
                        b'u' => c.to_ascii_lowercase(),
                        b'U' => c.to_ascii_uppercase(),
                        _ if c.is_ascii_lowercase() => c.to_ascii_uppercase(),
                        _ => c.to_ascii_lowercase(),
                    };
                    ed.set(i, d);
                }
            });
            self.vend();
            self.cur = first;
            return;
        }
        match op {
            b'y' | b'd' | b'c' => {
                let target = self.reg_target(reg, op == b'y');
                let mut count = 0;
                let del = op != b'y';
                self.block_each(|ed, p, q| {
                    if target.is_some() {
                        if count > 0 {
                            ed.reg_bytes(b"\n");
                        }
                        ed.reg_put(p, q);
                    }
                    if del {
                        ed.del(p, q);
                    }
                    count += 1;
                });
                if let Some(i) = target {
                    self.reg_end(i, Kind::Block);
                }
                self.vend();
                let s = self.ls(first);
                self.cur = self.piece(s, c1, c1, false).0;
                if op == b'c' {
                    self.block_insert(s, lines, c1, false);
                } else {
                    self.fix_normal();
                }
            }
            b'<' | b'>' => {
                self.vend();
                let e = self.le(z) + 1;
                self.shift(first, e, op == b'>', n1);
                self.cur = self.first_nb(first);
            }
            _ => self.vend(),
        }
    }

    /// Insert on the first line of a block, then repeat the text on the
    /// others at the same column (I, A and c in block mode). col NONE: at
    /// each line's end.
    fn block_insert(&mut self, first: usize, lines: usize, col: usize, append: bool) {
        let p = if col == NONE { Some(self.le(first)) } else { self.col_pos(first, col, append) };
        let p = match p {
            Some(p) => p,
            None => return,
        };
        self.cur = p;
        let before = self.lines();
        self.insert(1, b'i');
        if self.lines() != before || self.ins_end <= p {
            return;
        }
        let mut text = [0u8; 256];
        let len = (self.ins_end - p).min(text.len());
        text[..len].copy_from_slice(&self.t[p..p + len]);
        let mut s = self.ls(p);
        for _ in 1..lines {
            s = match self.next(s) {
                Some(x) => x,
                None => break,
            };
            let at = if col == NONE { Some(self.le(s)) } else { self.col_pos(s, col, append) };
            if let Some(at) = at {
                self.ins(at, &text[..len]);
            }
        }
        self.cur = p;
        self.fix_normal();
    }

    // ---- normal mode -----------------------------------------------------

    fn run(&mut self) {
        while !self.quit {
            self.rec_n = 0;
            self.rec_bad = false;
            self.rec_on = true;
            self.did = false;
            self.normal();
            self.rec_on = false;
            self.commit();
            if self.did && !self.rec_bad && self.rec_n > 0 {
                let n = self.rec_n;
                self.last[..n].copy_from_slice(&self.rec[..n]);
                self.last_n = n;
            }
            if self.mode != b'n' as u32 {
                self.mode = b'n' as u32;
            }
            self.fix_normal();
        }
    }

    fn normal(&mut self) {
        let (mut reg, mut count) = (0u32, 0usize);
        let mut k = self.key();
        self.msg.n = 0;
        loop {
            if k == b'"' as u32 {
                let r = self.key();
                if r == b'_' as u32 || reg_index(r).is_some() {
                    reg = r;
                } else {
                    return;
                }
                k = self.key();
            } else if (k >= b'1' as u32 && k <= b'9' as u32) || (k == b'0' as u32 && count > 0) {
                count = (count * 10 + (k - 48) as usize).min(999999);
                k = self.key();
            } else {
                break;
            }
        }
        let n1 = count.max(1);
        let has = count > 0;
        let k = match k {
            K_DEL => b'x' as u32,
            K_PGUP => ctrl(b'B'),
            K_PGDN => ctrl(b'F'),
            x => x,
        };
        match k {
            K_CLICK => {
                self.cur = self.mpos;
                self.fix_normal();
                self.set_want();
                return;
            }
            K_DRAG => {
                let c = self.mpos;
                self.cur = self.ppos;
                self.visual(b'v', Some((self.ppos, c)));
                return;
            }
            ESC => return,
            3 => {
                self.say(b"Type :q! and press Enter to quit without saving");
                return;
            }
            _ => {}
        }
        let c = if k < 128 { k as u8 } else { 0 };
        match c {
            b':' => self.ex_cmd(count, b""),
            b'i' => self.insert(n1, b'i'),
            b'a' => {
                if self.b(self.cur) != b'\n' {
                    self.cur += 1;
                }
                self.insert(n1, b'i');
            }
            b'I' => {
                self.cur = self.first_nb(self.ls(self.cur));
                self.insert(n1, b'i');
            }
            b'A' => {
                self.cur = self.le(self.cur);
                self.insert(n1, b'i');
            }
            b'o' | b'O' => {
                self.open_line(c == b'O');
                self.insert(1, b'i');
                // a count repeats the new line
                let s = self.ls(self.cur);
                for _ in 1..n1 {
                    let e = self.le(s) + 1;
                    self.dup(s, e, e);
                }
            }
            b'v' | b'V' | 0x16 => self.visual(c, None),
            b'd' | b'c' | b'y' | b'<' | b'>' => self.operator(c, false, reg, count),
            b'x' | b'X' | b's' => {
                let (op, m) = match c {
                    b'x' => (b'd', b'l'),
                    b'X' => (b'd', b'h'),
                    _ => (b'c', b'l'),
                };
                match self.motion(m as u32, false, n1, has, op) {
                    Some((p, _)) => {
                        let (a, z) = (self.cur.min(p), self.cur.max(p));
                        self.apply(op, false, reg, a, z, Kind::Excl, 1);
                    }
                    None if c == b's' => self.insert(1, b'i'),
                    None => self.feed_n = 0,
                }
            }
            b'D' | b'C' => {
                let p = if n1 > 1 { self.down(self.cur, n1 - 1).unwrap_or(self.cur) } else { self.cur };
                let e = self.le(p);
                self.apply(if c == b'D' { b'd' } else { b'c' }, false, reg, self.cur, e, Kind::Excl, 1);
                if c == b'D' {
                    self.fix_normal();
                }
            }
            b'S' | b'Y' => {
                let s = self.ls(self.cur);
                let z = if n1 > 1 { self.down(s, n1 - 1).unwrap_or(s) } else { s };
                self.apply(if c == b'S' { b'c' } else { b'y' }, false, reg, s, z, Kind::Line, 1);
            }
            b'p' | b'P' => self.paste(reg, c == b'P', n1),
            b'u' => {
                for _ in 0..n1 {
                    if !self.undo(false) {
                        break;
                    }
                }
                self.did = false;
                self.fix_normal();
            }
            0x12 => {
                for _ in 0..n1 {
                    if !self.undo(true) {
                        break;
                    }
                }
                self.did = false;
                self.fix_normal();
            }
            b'.' => self.repeat(has, count),
            b'J' => self.join(n1, true),
            b'r' => {
                let r = self.key();
                let e = self.le(self.cur);
                if r == ESC || r == 3 || r >= 0x100 || self.cur + n1 > e {
                    self.feed_n = 0;
                } else if r == ENTER || r == 13 {
                    self.del(self.cur, self.cur + n1);
                    self.ins(self.cur, b"\n");
                    self.cur += 1;
                } else {
                    for i in 0..n1 {
                        self.set(self.cur + i, r as u8);
                    }
                    self.cur += n1 - 1;
                }
            }
            b'R' => self.insert(n1, b'R'),
            b'~' => {
                let e = self.le(self.cur);
                for _ in 0..n1 {
                    if self.cur >= e {
                        break;
                    }
                    let ch = self.t[self.cur];
                    let d = if ch.is_ascii_lowercase() { ch.to_ascii_uppercase() } else { ch.to_ascii_lowercase() };
                    self.set(self.cur, d);
                    self.cur += 1;
                }
                self.fix_normal();
            }
            b'm' => {
                let r = self.key();
                if (b'a' as u32..=b'z' as u32).contains(&r) {
                    self.marks[(r - 97) as usize] = self.cur;
                }
            }
            b'q' => {
                if self.mac_reg != 0 {
                    let r = self.mac_reg as u32;
                    self.mac_reg = 0;
                    let len = self.mac_n.saturating_sub(1); // without this q
                    if let Some(i) = reg_index(r) {
                        self.reg_begin(i, (r as u8).is_ascii_uppercase());
                        let src = det(&self.mac[..len]);
                        self.reg_bytes(src);
                        self.reg_end(i, Kind::Excl);
                    }
                } else {
                    let r = self.key();
                    if r < 128 && (r as u8).is_ascii_alphabetic() {
                        self.mac_reg = r as u8;
                        self.mac_n = 0;
                    }
                }
            }
            b'@' => {
                let r = self.key();
                let r = if r == b'@' as u32 { self.last_mac } else { r };
                if r == b':' as u32 {
                    self.last_mac = r;
                    if self.lastex_n > 0 {
                        let ex = self.lastex;
                        for _ in 0..n1 {
                            self.push(b"\n");
                            self.push(&ex[..self.lastex_n]);
                            self.push(b":");
                        }
                    }
                } else if let Some(g) = self.reg_of(r) {
                    self.last_mac = r;
                    let src = self.reg_text(g);
                    for _ in 0..n1 {
                        if !self.push(src) {
                            break;
                        }
                    }
                } else {
                    self.err(b"Nothing in that register");
                }
            }
            b'Z' => {
                let r = self.key();
                if r == b'Z' as u32 {
                    self.ex(b"x");
                } else if r == b'Q' as u32 {
                    self.ex(b"q!");
                }
            }
            b'z' => {
                let r = self.key();
                let cl = self.ls(self.cur);
                let tr = self.text_rows();
                match r {
                    ENTER | 13 => {
                        self.top = cl;
                        self.cur = self.first_nb(cl);
                    }
                    _ => match r as u8 {
                        b't' => self.top = cl,
                        b'.' | b'z' => self.top = self.back_rows(cl, tr / 2),
                        b'-' | b'b' => self.top = self.back_rows(cl, tr - 1),
                        _ => {}
                    },
                }
            }
            b'g' => {
                let r = self.key();
                match r as u8 {
                    b'J' => self.join(n1, false),
                    b'v' => {
                        if self.lastv.0 != 0 {
                            let (m, a, c) = self.lastv;
                            self.visual(m as u8, Some((a, c)));
                        }
                    }
                    b'~' | b'u' | b'U' => self.operator(r as u8, true, reg, count),
                    b'I' => {
                        self.cur = self.ls(self.cur);
                        self.insert(n1, b'i');
                    }
                    _ => self.move_by(r, true, count, has),
                }
            }
            0x04 | 0x15 | 0x06 | 0x02 | 0x05 | 0x19 => self.scroll_cmd(c, has, n1),
            0x07 => self.info(),
            0x01 => self.increment(n1 as i64),
            0x18 => self.increment(-(n1 as i64)),
            b'&' => {
                if self.subn > 0 {
                    let s = self.ls(self.cur);
                    let e = self.le(s);
                    let sub = self.sub;
                    self.subst(s, e, &sub[..self.subn], false);
                }
            }
            _ => self.move_by(k, false, count, has),
        }
    }

    fn move_by(&mut self, k: u32, g: bool, count: usize, has: bool) {
        match self.motion(k, g, count, has, 0) {
            Some((p, _)) => {
                self.cur = p;
                self.fix_normal();
                if !self.vert {
                    self.set_want();
                }
                if k == b'$' as u32 || k == K_END {
                    self.want = NONE;
                }
            }
            None => self.feed_n = 0,
        }
    }

    fn scroll_cmd(&mut self, c: u8, has: bool, n1: usize) {
        let tr = self.text_rows();
        let lines = match c {
            0x04 | 0x15 => {
                if has { n1 } else { (tr / 2).max(1) }
            }
            0x06 | 0x02 => tr.saturating_sub(2).max(1) * n1,
            _ => n1,
        };
        let down = matches!(c, 0x04 | 0x06 | 0x05);
        match c {
            0x05 | 0x19 => {
                let t = if down { self.down(self.top, lines) } else { self.up(self.top, lines) };
                if let Some(t) = t {
                    self.top = t;
                }
                let (top, count) = self.visible_lines();
                let last = self.down(top, count - 1).unwrap_or(top);
                let cl = self.ls(self.cur);
                if cl < top {
                    self.cur = self.at_col(top, self.want, false);
                } else if cl > last {
                    self.cur = self.at_col(last, self.want, false);
                }
            }
            _ => {
                let p = if down { self.down(self.cur, lines) } else { self.up(self.cur, lines) };
                match p {
                    Some(p) => {
                        let t = if down { self.down(self.top, lines) } else { self.up(self.top, lines) };
                        if let Some(t) = t {
                            self.top = t;
                        }
                        self.cur = self.at_col(p, self.want, false);
                        if c == 0x06 || c == 0x02 {
                            self.cur = self.first_nb(p);
                        }
                    }
                    None => self.feed_n = 0,
                }
            }
        }
    }

    fn info(&mut self) {
        let mut m = Text::new();
        m.s(b"\"");
        if self.plen > 0 {
            m.s(&self.path[..self.plen]);
        } else {
            m.s(b"[No Name]");
        }
        m.s(b"\"");
        if self.dirty() {
            m.s(b" [Modified]");
        }
        let total = self.lines();
        m.s(b" ").num(total).s(if total == 1 { b" line --" } else { b" lines --" });
        m.num(self.line_no(self.cur) * 100 / total).s(b"%--");
        self.say(m.get());
    }

    fn repeat(&mut self, has: bool, count: usize) {
        if self.last_n == 0 {
            return;
        }
        let src = det(&self.last[..self.last_n]);
        if !has {
            self.push(src);
            return;
        }
        // a new count replaces the one the change was made with
        let mut i = 0;
        let mut pre = 0;
        if src.first() == Some(&b'"') && src.len() >= 2 {
            pre = 2;
            i = 2;
        }
        while i < src.len() && src[i].is_ascii_digit() {
            i += 1;
        }
        let mut d = [0u8; 20];
        let num = num_text(count as i64, &mut d).as_bytes();
        self.push(&src[i..]);
        self.push(num);
        self.push(&src[..pre]);
    }

    // ---- the command line ------------------------------------------------

    /// Reads a line after : / or ?, with history on Up and Down.
    fn prompt(&mut self, kind: u8) -> bool {
        let saved = self.mode;
        self.mode = kind as u32;
        let mut h = self.hist_n;
        let ok = loop {
            let k = self.key();
            match k {
                ESC | 3 => break false,
                ENTER | 13 => break true,
                BS => {
                    if self.cmd_n == 0 {
                        break false;
                    }
                    self.cmd_n -= 1;
                }
                0x15 => self.cmd_n = 0,
                0x17 => {
                    while self.cmd_n > 0 && self.cmd[self.cmd_n - 1] == b' ' {
                        self.cmd_n -= 1;
                    }
                    while self.cmd_n > 0 && self.cmd[self.cmd_n - 1] != b' ' {
                        self.cmd_n -= 1;
                    }
                }
                K_UP | K_DOWN => {
                    let oldest = self.hist_n.saturating_sub(HIST);
                    if k == K_UP && h > oldest {
                        h -= 1;
                    } else if k == K_DOWN && h < self.hist_n {
                        h += 1;
                    } else {
                        continue;
                    }
                    if h == self.hist_n {
                        self.cmd_n = 0;
                    } else {
                        let slot = h % HIST;
                        let n = self.hist_len[slot] as usize;
                        self.cmd[..n].copy_from_slice(&self.hist[slot * 128..slot * 128 + n]);
                        self.cmd_n = n;
                    }
                }
                0x12 => {
                    let r = self.key();
                    if let Some(g) = self.reg_of(r) {
                        for &c in self.reg_text(g) {
                            if c == b'\n' || self.cmd_n >= 127 {
                                break;
                            }
                            self.cmd[self.cmd_n] = c;
                            self.cmd_n += 1;
                        }
                    }
                }
                _ if (32..127).contains(&k) && self.cmd_n < 127 => {
                    self.cmd[self.cmd_n] = k as u8;
                    self.cmd_n += 1;
                }
                _ => {}
            }
        };
        self.mode = saved;
        if ok && self.cmd_n > 0 {
            let slot = self.hist_n % HIST;
            let n = self.cmd_n;
            self.hist[slot * 128..slot * 128 + n].copy_from_slice(&self.cmd[..n]);
            self.hist_len[slot] = n as u8;
            self.hist_n += 1;
        }
        ok
    }

    fn ex_cmd(&mut self, count: usize, prefill: &[u8]) {
        self.cmd_n = 0;
        let mut pre = Text::new();
        pre.s(prefill);
        if count > 0 && prefill.is_empty() {
            pre.s(b".,.+").num(count - 1);
        }
        self.cmd[..pre.n].copy_from_slice(pre.get());
        self.cmd_n = pre.n;
        if !self.prompt(b':') {
            return;
        }
        let c = self.cmd;
        let n = self.cmd_n;
        self.lastex = c;
        self.lastex_n = n;
        self.ex(&c[..n]);
        self.did = false; // . does not repeat : commands
    }

    /// One line number of an ex range: 5 . $ 'a /pat/ with +N and -N.
    fn addr(&mut self, c: &[u8], i: &mut usize) -> Result<Option<usize>, &'static [u8]> {
        let cur = self.line_no(self.cur) as isize;
        let mut v: Option<isize> = None;
        match c.get(*i) {
            Some(d) if d.is_ascii_digit() => {
                let mut x = 0isize;
                while let Some(d) = c.get(*i).filter(|d| d.is_ascii_digit()) {
                    x = (x * 10 + (d - b'0') as isize).min(1 << 24);
                    *i += 1;
                }
                v = Some(x);
            }
            Some(b'.') => {
                *i += 1;
                v = Some(cur);
            }
            Some(b'$') => {
                *i += 1;
                v = Some(self.lines() as isize);
            }
            Some(b'\'') => {
                let m = c.get(*i + 1).copied().unwrap_or(0) as u32;
                *i += 2;
                let p = self.mark(m).ok_or(b"Mark not set" as &[u8])?;
                v = Some(self.line_no(p) as isize);
            }
            Some(&d) if d == b'/' || d == b'?' => {
                *i += 1;
                let mut pat = Text::new();
                while *i < c.len() && c[*i] != d {
                    pat.s(&c[*i..*i + 1]);
                    *i += 1;
                }
                if *i < c.len() {
                    *i += 1;
                }
                if pat.n > 0 {
                    self.set_pat(&pat.b[..pat.n]);
                }
                let from = if d == b'/' { self.le(self.cur) } else { self.ls(self.cur) };
                let (p, _) = self.find(from, d == b'?').ok_or(b"Pattern not found" as &[u8])?;
                v = Some(self.line_no(p) as isize);
            }
            _ => {}
        }
        while let Some(&s) = c.get(*i).filter(|&&s| s == b'+' || s == b'-') {
            *i += 1;
            let mut x = 0isize;
            let mut any = false;
            while let Some(d) = c.get(*i).filter(|d| d.is_ascii_digit()) {
                x = (x * 10 + (d - b'0') as isize).min(1 << 24);
                *i += 1;
                any = true;
            }
            if !any {
                x = 1;
            }
            v = Some(v.unwrap_or(cur) + if s == b'+' { x } else { -x });
        }
        Ok(v.map(|x| x.max(0) as usize))
    }

    fn ex(&mut self, c: &[u8]) {
        let mut i = 0;
        while i < c.len() && (c[i] == b':' || c[i] == b' ') {
            i += 1;
        }
        let cur = self.line_no(self.cur);
        let last = self.lines();
        let (mut l1, mut l2, mut ranged) = (cur, cur, false);
        if c.get(i) == Some(&b'%') {
            i += 1;
            l1 = 1;
            l2 = last;
            ranged = true;
        } else {
            match self.addr(c, &mut i) {
                Err(e) => return self.err(e),
                Ok(Some(a)) => {
                    l1 = a;
                    l2 = a;
                    ranged = true;
                }
                Ok(None) => {}
            }
            while c.get(i) == Some(&b',') || c.get(i) == Some(&b';') {
                i += 1;
                match self.addr(c, &mut i) {
                    Err(e) => return self.err(e),
                    Ok(Some(b)) => l2 = b,
                    Ok(None) => l2 = cur,
                }
                ranged = true;
            }
        }
        if l1 > l2 {
            core::mem::swap(&mut l1, &mut l2);
        }
        while i < c.len() && c[i] == b' ' {
            i += 1;
        }
        let s = i;
        while i < c.len() && c[i].is_ascii_alphabetic() {
            i += 1;
        }
        if i == s && i < c.len() && b"&<>!=".contains(&c[i]) {
            let first = c[i];
            while i < c.len() && c[i] == first {
                i += 1;
            }
        }
        // :s and :g take their delimiter straight after the name
        let name = &c[s..i];
        let bang = c.get(i) == Some(&b'!');
        if bang {
            i += 1;
        }
        while i < c.len() && c[i] == b' ' {
            i += 1;
        }
        let arg = &c[i..];
        if l2 > last {
            if !name.is_empty() {
                return self.err(b"Invalid range");
            }
            l2 = last;
            l1 = l1.min(last);
        }
        let l1 = l1.max(1);
        let a = self.line_at(l1);
        let b = self.line_at(l2);
        let first = name.first().copied().unwrap_or(0);
        if name.is_empty() {
            if ranged {
                self.marks[28] = self.cur;
                self.cur = self.first_nb(b);
            }
        } else if is(name, b"w", b"write") || is(name, b"wq", b"wq") || is(name, b"x", b"xit") || is(name, b"exi", b"exit") {
            let quit = name != b"w" && !is(name, b"w", b"write");
            let only_if_changed = first == b'x' || first == b'e';
            let mut path = [0u8; 128];
            let pl = if arg.is_empty() { self.plen } else { arg.len().min(127) };
            if arg.is_empty() {
                path[..pl].copy_from_slice(&self.path[..pl]);
            } else {
                path[..pl].copy_from_slice(&arg[..pl]);
            }
            if pl == 0 {
                return self.err(b"No file name: use :w name");
            }
            if self.plen == 0 {
                self.path = path;
                self.plen = pl;
            }
            if !(only_if_changed && !self.dirty()) {
                let whole = !ranged;
                let (from, to) = if whole { (0, self.n) } else { (a, self.le(b) + 1) };
                if !self.write(&path[..pl], from, to, whole) {
                    return;
                }
            }
            if quit {
                self.quit = true;
            }
        } else if is(name, b"q", b"quit") || is(name, b"qa", b"qall") {
            if self.dirty() && !bang {
                return self.err(b"No write since last change (add ! to override)");
            }
            self.quit = true;
        } else if is(name, b"e", b"edit") {
            if self.dirty() && !bang {
                return self.err(b"No write since last change (add ! to override)");
            }
            let mut path = [0u8; 128];
            let pl = if arg.is_empty() { self.plen } else { arg.len().min(127) };
            if arg.is_empty() {
                path[..pl].copy_from_slice(&self.path[..pl]);
            } else {
                path[..pl].copy_from_slice(&arg[..pl]);
            }
            if pl == 0 {
                return self.err(b"No file name");
            }
            self.load(&path[..pl]);
        } else if is(name, b"sav", b"saveas") {
            if arg.is_empty() {
                return self.err(b"Give a file name");
            }
            let pl = arg.len().min(127);
            let mut path = [0u8; 128];
            path[..pl].copy_from_slice(&arg[..pl]);
            if self.write(&path[..pl], 0, self.n, false) {
                self.path = path;
                self.plen = pl;
                self.saved = self.depth;
            }
        } else if is(name, b"f", b"file") {
            if !arg.is_empty() {
                let pl = arg.len().min(127);
                self.path[..pl].copy_from_slice(&arg[..pl]);
                self.plen = pl;
                self.saved = NONE;
            }
            self.info();
        } else if is(name, b"r", b"read") {
            if arg.is_empty() {
                return self.err(b"Give a file name");
            }
            self.read_into(arg, if l2 == 0 { 0 } else { self.le(b) + 1 });
        } else if is(name, b"s", b"substitute") || first == b'&' {
            let e = self.le(b);
            let mut arg2 = [0u8; 128];
            let n = arg.len().min(128);
            arg2[..n].copy_from_slice(&arg[..n]);
            self.subst(a, e, &arg2[..n], false);
        } else if is(name, b"g", b"global") || is(name, b"v", b"vglobal") {
            let (l1, l2) = if ranged { (l1, l2) } else { (1, last) };
            let mut arg2 = [0u8; 128];
            let n = arg.len().min(128);
            arg2[..n].copy_from_slice(&arg[..n]);
            self.global(l1, l2, &arg2[..n], bang || first == b'v');
        } else if is(name, b"d", b"delete") || is(name, b"y", b"yank") {
            let reg = arg.first().copied().unwrap_or(0) as u32;
            let op = if first == b'd' { b'd' } else { b'y' };
            let keep = self.cur;
            self.apply(op, false, reg, a, b, Kind::Line, 1);
            if op == b'y' {
                self.cur = keep;
            }
        } else if is(name, b"m", b"move") || is(name, b"t", b"t") || is(name, b"co", b"copy") {
            let mut j = 0;
            let to = match self.addr(arg, &mut j) {
                Ok(Some(t)) => t.min(last),
                _ => return self.err(b"Give a line number to move or copy to"),
            };
            let (from, end) = (a, self.le(b) + 1);
            if first == b'm' {
                if to >= l1 && to < l2 {
                    return self.err(b"Cannot move lines into themselves");
                }
                if to == l2 {
                    return;
                }
                // keep the lines in the hidden register while they move
                self.reg_begin(28, false);
                self.reg_put(from, end);
                self.reg_end(28, Kind::Line);
                let len = end - from;
                self.del(from, end);
                let to = if to > l2 { to - (l2 - l1 + 1) } else { to };
                let at = if to == 0 { 0 } else { self.le(self.line_at(to)) + 1 };
                let g = self.regs[28];
                let src = self.reg_text(g);
                self.ins(at, src);
                self.cur = self.first_nb(self.ls(at + len - 1));
            } else {
                let at = if to == 0 { 0 } else { self.le(self.line_at(to)) + 1 };
                self.dup(from, end, at);
                let len = end - from;
                self.cur = self.first_nb(self.ls(at + len - 1));
            }
        } else if is(name, b"j", b"join") {
            let count = if l1 == l2 { 2 } else { l2 - l1 + 1 };
            self.cur = a;
            self.join(count, !bang);
        } else if first == b'>' || first == b'<' {
            let e = self.le(b) + 1;
            self.shift(a, e, first == b'>', name.len());
            self.cur = self.first_nb(a);
        } else if is(name, b"pu", b"put") {
            let reg = arg.first().copied().unwrap_or(0) as u32;
            match self.reg_of(reg) {
                Some(g) if g.kind == Kind::Line => {
                    self.cur = if l2 == 0 { 0 } else { b };
                    self.paste(reg, l2 == 0, 1);
                }
                Some(g) => {
                    let at = if l2 == 0 { 0 } else { self.le(b) + 1 };
                    let src = self.reg_text(g);
                    self.ins(at, src);
                    self.ins(at + src.len(), b"\n");
                    self.cur = at;
                }
                None => self.err(b"Nothing in that register"),
            }
        } else if is(name, b"u", b"undo") {
            self.undo(false);
        } else if is(name, b"red", b"redo") {
            self.undo(true);
        } else if is(name, b"noh", b"nohlsearch") {
            self.hl = false;
        } else if is(name, b"se", b"set") {
            let mut arg2 = [0u8; 128];
            let n = arg.len().min(128);
            arg2[..n].copy_from_slice(&arg[..n]);
            self.options(&arg2[..n]);
        } else if is(name, b"reg", b"registers") || is(name, b"di", b"display") {
            self.list_registers();
        } else if name == b"marks" {
            self.list_marks();
        } else if is(name, b"h", b"help") {
            self.show(HELP);
        } else if is(name, b"k", b"k") || is(name, b"mar", b"mark") {
            match arg.first() {
                Some(&m) if m.is_ascii_lowercase() => self.marks[(m - b'a') as usize] = b,
                _ => self.err(b"Give a mark letter, a to z"),
            }
        } else if first == b'=' {
            let mut m = Text::new();
            m.num(if ranged { l2 } else { last });
            self.say(m.get());
        } else if first == b'!' {
            self.err(b"Shell commands are not supported in vi");
        } else {
            let mut m = Text::new();
            m.s(b"Not an editor command: ").s(name);
            self.err(m.get());
        }
    }

    fn options(&mut self, arg: &[u8]) {
        if arg.is_empty() || arg == b"all" {
            let mut m = Text::new();
            m.s(if self.nu { b"  number" } else { b"  nonumber" });
            m.s(if self.wrap { b"  wrap" } else { b"  nowrap" });
            m.s(if self.ic { b"  ignorecase" } else { b"  noignorecase" });
            m.s(if self.hls { b"  hlsearch" } else { b"  nohlsearch" });
            m.s(if self.ai { b"  autoindent" } else { b"  noautoindent" });
            m.s(if self.et { b"  expandtab" } else { b"  noexpandtab" });
            m.s(b"  tabstop=").num(self.ts);
            self.say(m.get());
            return;
        }
        for word in arg.split(|&c| c == b' ').filter(|w| !w.is_empty()) {
            let (name, val) = match word.iter().position(|&c| c == b'=') {
                Some(k) => (&word[..k], &word[k + 1..]),
                None => (word, &b""[..]),
            };
            let known = |n: &[u8]| {
                matches!(n, b"nu" | b"number" | b"wrap" | b"ic" | b"ignorecase" | b"hls" | b"hlsearch" | b"ai" | b"autoindent" | b"et" | b"expandtab")
            };
            let (off, base) = if name.starts_with(b"no") && known(&name[2..]) { (true, &name[2..]) } else { (false, name) };
            match base {
                b"nu" | b"number" => self.nu = !off,
                b"wrap" => self.wrap = !off,
                b"ic" | b"ignorecase" => self.ic = !off,
                b"hls" | b"hlsearch" => {
                    self.hls = !off;
                    self.hl = !off;
                }
                b"ai" | b"autoindent" => self.ai = !off,
                b"et" | b"expandtab" => self.et = !off,
                b"ts" | b"tabstop" | b"sw" | b"shiftwidth" => {
                    let mut v = 0;
                    for &d in val {
                        if !d.is_ascii_digit() {
                            v = 0;
                            break;
                        }
                        v = v * 10 + (d - b'0') as usize;
                    }
                    if v == 0 || v > 16 {
                        return self.err(b"Tab stops go from 1 to 16");
                    }
                    self.ts = v;
                }
                _ => {
                    let mut m = Text::new();
                    m.s(b"Unknown option: ").s(name);
                    return self.err(m.get());
                }
            }
        }
        self.full = true;
    }

    fn list_registers(&mut self) {
        let mut out = [0u8; 2048];
        let mut n = 0;
        let mut add = |s: &[u8], n: &mut usize| {
            for &c in s {
                if *n < out.len() {
                    out[*n] = c;
                    *n += 1;
                }
            }
        };
        add(b"--- Registers ---", &mut n);
        let width = self.cols.saturating_sub(8).max(10);
        for i in 0..28 {
            let g = self.regs[i];
            if g.len == 0 {
                continue;
            }
            let name = match i {
                0 => b'"',
                27 => b'0',
                _ => b'a' + (i - 1) as u8,
            };
            add(&[b'\n', b'"', name, b' ', b' '], &mut n);
            if g.kind == Kind::Line {
                add(b"(lines) ", &mut n);
            }
            let text = self.reg_text(g);
            for &c in text.iter().take(width) {
                if c == b'\n' {
                    add(b"^J", &mut n);
                } else if c < 32 {
                    add(&[b'^', c + 64], &mut n);
                } else {
                    add(&[c], &mut n);
                }
            }
        }
        self.show(&out[..n]);
    }

    fn list_marks(&mut self) {
        let mut out = [0u8; 1600];
        let mut n = 0;
        let mut add = |s: &[u8], n: &mut usize| {
            for &c in s {
                if *n < out.len() {
                    out[*n] = c;
                    *n += 1;
                }
            }
        };
        add(b"mark line  col", &mut n);
        for i in 0..29 {
            let p = self.marks[i];
            if p == NONE || p >= self.n {
                continue;
            }
            let name = match i {
                26 => b'<',
                27 => b'>',
                28 => b'\'',
                _ => b'a' + i as u8,
            };
            let mut t = Text::new();
            t.s(&[b'\n', b' ', name, b' ', b' ']).num(self.line_no(p)).s(b"  ").num(p - self.ls(p));
            add(t.get(), &mut n);
        }
        self.show(&out[..n]);
    }

    /// :s — `arg` is /pattern/replacement/flags. Works on the lines from
    /// the one at `a` to the one ending at `stop`. Returns the count.
    fn subst(&mut self, a: usize, stop: usize, arg: &[u8], quiet: bool) -> usize {
        let arg = if arg.is_empty() || arg[0].is_ascii_alphanumeric() || arg[0] == b' ' {
            if self.subn == 0 {
                self.err(b"No previous substitute");
                return 0;
            }
            let mut whole = [0u8; 128];
            let n = self.subn;
            whole[..n].copy_from_slice(&self.sub[..n]);
            // flags given after a bare :s are added
            let extra = arg.len().min(128 - n);
            whole[n..n + extra].copy_from_slice(&arg[..extra]);
            return self.subst_parsed(a, stop, &whole[..n + extra], quiet);
        } else {
            arg
        };
        let n = arg.len().min(128);
        self.sub[..n].copy_from_slice(&arg[..n]);
        self.subn = n;
        self.subst_parsed(a, stop, arg, quiet)
    }

    fn subst_parsed(&mut self, a: usize, stop: usize, arg: &[u8], quiet: bool) -> usize {
        let d = arg[0];
        let mut i = 1;
        let part = |i: &mut usize| {
            let mut t = Text::new();
            while *i < arg.len() && arg[*i] != d {
                if arg[*i] == b'\\' && *i + 1 < arg.len() && arg[*i + 1] == d {
                    *i += 1;
                    t.s(&[d]);
                } else if arg[*i] == b'\\' && *i + 1 < arg.len() {
                    t.s(&arg[*i..*i + 2]);
                    *i += 1;
                } else {
                    t.s(&arg[*i..*i + 1]);
                }
                *i += 1;
            }
            if *i < arg.len() {
                *i += 1;
            }
            t
        };
        let pat = part(&mut i);
        let rep = part(&mut i);
        let flags = &arg[i.min(arg.len())..];
        if pat.n > 0 {
            self.set_pat(&pat.b[..pat.n]);
        } else if self.patn == 0 {
            self.err(b"No previous search pattern");
            return 0;
        }
        let all = flags.contains(&b'g');
        let saved_ic = self.ic;
        if flags.contains(&b'i') {
            self.ic = true;
        } else if flags.contains(&b'I') {
            self.ic = false;
        }
        let (mut p, mut stop, mut count, mut last_line, mut lines) = (a, stop, 0, NONE, 0);
        while p <= stop && p < self.n {
            let e = self.le(p);
            let mut q = p;
            let mut found = None;
            while q <= e {
                if let Some(m) = self.re_at(q) {
                    found = Some((q, m));
                    break;
                }
                q += 1;
            }
            let (q, m) = match found {
                Some(x) => x,
                None => {
                    p = e + 1;
                    continue;
                }
            };
            // build the replacement: & is the match, \r or \n a line break
            let mut r = [0u8; 512];
            let mut rn = 0;
            let mut j = 0;
            {
                let mut add = |s: &[u8]| {
                    for &c in s {
                        if rn < r.len() {
                            r[rn] = c;
                            rn += 1;
                        }
                    }
                };
                while j < rep.n {
                    let c = rep.b[j];
                    if c == b'&' {
                        add(&self.t[q..m]);
                    } else if c == b'\\' && j + 1 < rep.n {
                        j += 1;
                        match rep.b[j] {
                            b'n' | b'r' => add(b"\n"),
                            b't' => add(b"\t"),
                            b'0' => add(&self.t[q..m]),
                            x => add(&[x]),
                        }
                    } else {
                        add(&[c]);
                    }
                    j += 1;
                }
            }
            if self.n - (m - q) + rn > self.t.len() {
                self.err(b"Not enough room: the text would be too big");
                break;
            }
            self.del(q, m);
            self.ins(q, &r[..rn]);
            count += 1;
            let ls = self.ls(q);
            if ls != last_line {
                lines += 1;
                last_line = ls;
            }
            stop = stop + rn - (m - q);
            let after = q + rn;
            p = if !all {
                self.le(after) + 1
            } else if m == q {
                after + 1
            } else {
                after
            };
        }
        self.ic = saved_ic;
        if count == 0 {
            if !quiet {
                let mut m = Text::new();
                m.s(b"Pattern not found: ").s(&self.pat[..self.patn]);
                self.err(m.get());
            }
            return 0;
        }
        self.cur = self.first_nb(self.ls(last_line.min(self.n - 1)));
        if !quiet && count > 1 {
            let mut m = Text::new();
            m.num(count).s(b" substitutions on ").num(lines).s(if lines == 1 { b" line" } else { b" lines" });
            self.say(m.get());
        }
        count
    }

    /// :g/pattern/command — runs the command on every matching line (with
    /// invert, every other line), from the bottom up.
    fn global(&mut self, l1: usize, l2: usize, arg: &[u8], invert: bool) {
        if arg.is_empty() {
            return self.err(b"Give a pattern: :g/pattern/command");
        }
        let d = arg[0];
        let mut i = 1;
        let mut pat = Text::new();
        while i < arg.len() && arg[i] != d {
            if arg[i] == b'\\' && i + 1 < arg.len() && arg[i + 1] == d {
                i += 1;
            }
            pat.s(&arg[i..i + 1]);
            i += 1;
        }
        if pat.n > 0 {
            self.set_pat(&pat.b[..pat.n]);
        }
        if i < arg.len() {
            i += 1;
        }
        let mut cmd = [0u8; 128];
        let rest = &arg[i.min(arg.len())..];
        let cn = rest.len().min(128);
        cmd[..cn].copy_from_slice(&rest[..cn]);
        let cmd = &cmd[..cn];
        let mut s = self.line_at(l2);
        let mut hits = 0;
        for _ in l1..=l2 {
            let e = self.le(s);
            let mut hit = false;
            let mut p = s;
            while p <= e {
                if self.re_at(p).is_some() {
                    hit = true;
                    break;
                }
                p += 1;
            }
            if hit != invert {
                hits += 1;
                if cmd.is_empty() || cmd == b"p" {
                    // just count them
                } else if cmd == b"d" || cmd == b"delete" {
                    self.del(s, e + 1);
                } else if cmd[0] == b's' {
                    self.subst(s, e, &cmd[1..], true);
                } else {
                    self.cur = s;
                    self.ex(cmd);
                }
            }
            if s == 0 {
                break;
            }
            s = self.ls(s - 1);
        }
        if hits == 0 {
            let mut m = Text::new();
            m.s(b"Pattern not found: ").s(&self.pat[..self.patn]);
            return self.err(m.get());
        }
        self.cur = self.first_nb(self.ls(self.cur.min(self.n - 1)));
        let mut m = Text::new();
        m.num(hits).s(if hits == 1 { b" line matched" } else { b" lines matched" });
        self.say(m.get());
    }

    // ---- files -----------------------------------------------------------

    fn load(&mut self, path: &[u8]) -> bool {
        let pl = path.len().min(127);
        let mut name = [0u8; 128];
        name[..pl].copy_from_slice(&path[..pl]);
        self.n = 0;
        self.t[0] = b'\n';
        let mut ok = true;
        let mut m = Text::new();
        m.s(b"\"").s(&name[..pl]).s(b"\" ");
        match stat(as_str(&name[..pl])) {
            Ok(e) if e.is_dir() => {
                m.s(b"is a folder");
                ok = false;
            }
            _ => match File::open(as_str(&name[..pl]), READ_ONLY) {
                Ok(f) => {
                    let mut total = 0;
                    loop {
                        if total > MAX_FILE {
                            break;
                        }
                        let end = (total + 4096).min(MAX_FILE + 1);
                        match f.read(&mut self.t[total..end]) {
                            Ok(0) => break,
                            Ok(k) => total += k,
                            Err(code) => {
                                m.s(error_text(code).as_bytes());
                                ok = false;
                                break;
                            }
                        }
                    }
                    if total > MAX_FILE {
                        m.s(b"is too big: vi edits files up to 256 KB");
                        ok = false;
                    } else if ok {
                        self.n = total;
                        let lines = self.t[..total].iter().filter(|&&c| c == b'\n').count();
                        let partial = total > 0 && self.t[total - 1] != b'\n';
                        m.num(lines + partial as usize).s(b"L, ").num(total).s(b"B");
                        if partial {
                            m.s(b" [noeol]");
                        }
                    }
                }
                Err(_) => {
                    m.s(b"[New]");
                }
            },
        }
        if !ok {
            self.n = 0;
        }
        if self.n == 0 || self.t[self.n - 1] != b'\n' {
            self.t[self.n] = b'\n';
            self.n += 1;
        }
        self.cur = 0;
        self.top = 0;
        self.left = 0;
        self.want = 0;
        self.u_top = 0;
        self.u_red = self.u.len();
        self.depth = 0;
        self.saved = 0;
        self.changed = false;
        self.lo = NONE;
        let n = self.n;
        self.sh[..n].copy_from_slice(&self.t[..n]);
        self.shn = n;
        for k in self.marks.iter_mut() {
            *k = NONE;
        }
        self.lastv = (0, 0, 0);
        if ok {
            self.path = name;
            self.plen = pl;
            self.say(m.get());
        } else {
            self.plen = 0; // so :w cannot overwrite what could not be read
            self.err(m.get());
        }
        self.full = true;
        ok
    }

    fn read_into(&mut self, path: &[u8], at: usize) {
        let pl = path.len().min(127);
        let mut name = [0u8; 128];
        name[..pl].copy_from_slice(&path[..pl]);
        let f = match File::open(as_str(&name[..pl]), READ_ONLY) {
            Ok(f) => f,
            Err(code) => {
                let mut m = Text::new();
                m.s(b"Can't read ").s(&name[..pl]).s(b": ").s(error_text(code).as_bytes());
                return self.err(m.get());
            }
        };
        let mut buf = [0u8; 1024];
        let mut p = at;
        loop {
            match f.read(&mut buf) {
                Ok(0) | Err(_) => break,
                Ok(k) => {
                    if !self.ins(p, &buf[..k]) {
                        break;
                    }
                    p += k;
                }
            }
        }
        if p > at && self.t[p - 1] != b'\n' {
            self.ins(p, b"\n");
        }
        self.cur = self.first_nb(at.min(self.n - 1));
    }

    fn write(&mut self, path: &[u8], a: usize, b: usize, whole: bool) -> bool {
        self.commit();
        let mut name = [0u8; 128];
        let pl = path.len().min(127);
        name[..pl].copy_from_slice(&path[..pl]);
        let f = match File::open(as_str(&name[..pl]), WRITE_ONLY | CREATE | TRUNCATE) {
            Ok(f) => f,
            Err(code) => {
                let mut m = Text::new();
                m.s(b"Can't write ").s(&name[..pl]).s(b": ").s(error_text(code).as_bytes());
                self.err(m.get());
                return false;
            }
        };
        // an empty buffer is saved as an empty file
        let end = if whole && self.n == 1 { a } else { b };
        let mut p = a;
        while p < end {
            match f.write(&self.t[p..end.min(p + 4096)]) {
                Ok(k) if k > 0 => p += k,
                _ => {
                    self.err(b"Write failed: the disk may be full");
                    return false;
                }
            }
        }
        let lines = self.t[a..end].iter().filter(|&&c| c == b'\n').count();
        let mut m = Text::new();
        m.s(b"\"").s(&name[..pl]).s(b"\" ").num(lines).s(b"L, ").num(end - a).s(b"B written");
        self.say(m.get());
        if whole && name[..pl] == self.path[..self.plen] {
            self.saved = self.depth;
        }
        true
    }
}

fn main(args: Args) -> i32 {
    let win = Window::open();
    let mut e = Ed {
        t: take(TEXT_CAP),
        n: 1,
        sh: take(TEXT_CAP),
        shn: 1,
        lo: NONE,
        changed: false,
        did: false,
        u: take(UNDO_CAP),
        u_top: 0,
        u_red: UNDO_CAP,
        depth: 0,
        saved: 0,
        r: take(REG_CAP),
        r_used: 0,
        r_tmp: 0,
        r_full: false,
        regs: [Reg { off: 0, len: 0, kind: Kind::Excl }; 29],
        unnamed: 0,
        scr: take16(MAXR * MAXC),
        old: take16(MAXR * MAXC),
        map: take32(MAXR * MAXC),
        feed: take(4096),
        feed_n: 0,
        rec: take(2048),
        rec_n: 0,
        rec_on: false,
        rec_bad: false,
        last: take(2048),
        last_n: 0,
        mac: take(4096),
        mac_n: 0,
        mac_reg: 0,
        last_mac: 0,
        more: take(2048),
        more_n: 0,
        hist: take(HIST * 128),
        hist_len: [0; HIST],
        hist_n: 0,
        cmd: [0; 128],
        cmd_n: 0,
        lastex: [0; 128],
        lastex_n: 0,
        cur: 0,
        want: 0,
        top: 0,
        left: 0,
        vstart: 0,
        ins_end: 0,
        rows: 0,
        cols: 0,
        gut: 0,
        tc: 1,
        pw: 0,
        ph: 0,
        path: [0; 128],
        plen: 0,
        msg: Text::new(),
        merr: false,
        pat: [0; 128],
        patn: 0,
        back: false,
        hl: false,
        sub: [0; 128],
        subn: 0,
        nu: false,
        wrap: true,
        ts: 4,
        ic: false,
        hls: true,
        ai: true,
        et: true,
        marks: [NONE; 29],
        mode: b'n' as u32,
        lastv: (0, 0, 0),
        fkind: 0,
        fch: 0,
        vert: false,
        win,
        full: true,
        crow: NONE,
        ccol: 0,
        mpos: 0,
        ppos: 0,
        quit: false,
    };
    e.t[0] = b'\n';
    e.sh[0] = b'\n';
    if e.win.is_none() {
        raw_keys(true);
        screen_clear();
    }
    if args.len() > 1 {
        let path = args.get(1).as_bytes();
        e.load(path);
    }
    e.run();
    e.leave();
    0
}
