//! files [folder]: a file browser window: open, preview, search, rename, delete, copy and move.
//!
//! One row per file or folder, folders first. Enter or a double-click opens
//! the item in the right program (vi, paint, or a new terminal for programs
//! and scripts); Space shows a preview. Typing filters the folder by name.
//! Ctrl+C, Ctrl+X and Ctrl+V copy and move; a right-click opens a menu.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const MAX_ITEMS: usize = 512;
const PATH: usize = 256;
const ROW: i32 = 18;
const TOP: i32 = 40; // the path bar and the column header or search box
const PREVIEW_BYTES: usize = 8192;

const BACK: u32 = 0x16191E;
const BAR: u32 = 0x22262E;
const TEXT: u32 = 0xC8CDD5;
const DIM: u32 = 0x5C6370;
const SELECT: u32 = 0x2B4F81;
const ACCENT: u32 = 0x6FA8F5;
const FOLDER: u32 = 0xFCE94F;
const PROGRAM: u32 = 0x8AE234;
const PICTURE: u32 = 0xD49BE8;
const SCRIPT: u32 = 0x34E2E2;
const ERROR: u32 = 0xFF6B6B;
const MENU_BACK: u32 = 0x2C313A;

const ESC: u16 = 27;
const ENTER: u16 = 10;
const BACKSPACE: u16 = 8;

#[derive(Clone, Copy)]
struct Item {
    name: [u8; 32],
    len: u8,
    dir: bool,
    size: u32,
}

impl Item {
    fn name(&self) -> &str {
        unsafe { core::str::from_utf8_unchecked(&self.name[..self.len as usize]) }
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Kind {
    Up,
    Folder,
    Program,
    Script,
    Picture,
    Text,
}

impl Kind {
    fn label(self) -> &'static str {
        match self {
            Kind::Up => "",
            Kind::Folder => "Folder",
            Kind::Program => "Program",
            Kind::Script => "Script",
            Kind::Picture => "Picture",
            Kind::Text => "Text",
        }
    }

    fn color(self) -> u32 {
        match self {
            Kind::Up | Kind::Folder => FOLDER,
            Kind::Program => PROGRAM,
            Kind::Script => SCRIPT,
            Kind::Picture => PICTURE,
            Kind::Text => ACCENT,
        }
    }
}

/// What the bottom line is busy with.
#[derive(Clone, Copy, PartialEq)]
enum Mode {
    Browse,
    NewFile,
    NewFolder,
    Rename,
    ConfirmDelete,
    ConfirmDeleteAll,
    Menu,
}

const MENU: [&str; 9] = ["Open", "Preview", "Rename", "Delete", "Copy", "Cut", "Paste", "New file", "New folder"];

struct Browser {
    win: Window,
    w: i32,
    h: i32,
    items: &'static mut [Item],
    count: usize,
    view: [u16; MAX_ITEMS],
    shown: usize,
    sel: usize,
    top: usize,
    cwd: [u8; PATH],
    cwd_n: usize,
    search: [u8; 32],
    search_n: usize,
    by_size: bool,
    preview: bool,
    pre: &'static mut [u8],
    pre_n: usize,
    pre_for: [u8; 32],
    pre_for_n: usize,
    mode: Mode,
    input: [u8; 32],
    input_n: usize,
    target: [u8; 32], // the item a prompt or confirmation is about
    target_n: usize,
    message: [u8; 96],
    message_n: usize,
    message_error: bool,
    clip: [u8; PATH],
    clip_n: usize,
    clip_cut: bool,
    menu_x: i32,
    menu_y: i32,
    menu_sel: usize,
    last_click: u32,
    last_click_row: usize,
    signature: u32,
}

fn lower(c: u8) -> u8 {
    if c.is_ascii_uppercase() { c + 32 } else { c }
}

fn contains(hay: &[u8], needle: &[u8]) -> bool {
    needle.is_empty() || hay.windows(needle.len()).any(|w| w.iter().zip(needle).all(|(a, b)| lower(*a) == lower(*b)))
}

fn less(a: &[u8], b: &[u8]) -> bool {
    for (x, y) in a.iter().zip(b) {
        if lower(*x) != lower(*y) {
            return lower(*x) < lower(*y);
        }
    }
    a.len() < b.len()
}

fn size_text(size: u32, out: &mut [u8; 16]) -> usize {
    let mut b = [0u8; 20];
    let (value, unit) = if size < 1024 {
        (size as i64 * 10, " B")
    } else if size < 1024 * 1024 {
        ((size as i64 * 10 + 512) / 1024, " KB")
    } else {
        ((size as i64 * 10 + 512 * 1024) / (1024 * 1024), " MB")
    };
    let mut n = 0;
    let mut push = |s: &[u8], n: &mut usize| {
        for &c in s {
            if *n < out.len() {
                out[*n] = c;
                *n += 1;
            }
        }
    };
    if unit == " B" {
        push(num_text(value / 10, &mut b).as_bytes(), &mut n);
    } else {
        push(num_text(value / 10, &mut b).as_bytes(), &mut n);
        push(b".", &mut n);
        push(num_text(value % 10, &mut b).as_bytes(), &mut n);
    }
    push(unit.as_bytes(), &mut n);
    n
}

fn text_of(bytes: &[u8]) -> &str {
    unsafe { core::str::from_utf8_unchecked(bytes) }
}

/// A name the shell and spawn can pass around: no spaces or slashes.
fn good_name(name: &[u8]) -> bool {
    !name.is_empty() && name != b"." && name != b".." && name.len() < 32 && name.iter().all(|&c| c > b' ' && c < 127 && c != b'/')
}

impl Browser {
    fn cwd(&self) -> &str {
        text_of(&self.cwd[..self.cwd_n])
    }

    fn path_of<'a>(&self, name: &str, space: &'a mut [u8; PATH]) -> &'a str {
        join_path(self.cwd(), name, space)
    }

    fn say(&mut self, parts: &[&str], error: bool) {
        self.message_n = 0;
        for p in parts {
            for &c in p.as_bytes() {
                if self.message_n < self.message.len() {
                    self.message[self.message_n] = c;
                    self.message_n += 1;
                }
            }
        }
        self.message_error = error;
    }

    fn fail(&mut self, what: &str, name: &str, code: Error) {
        self.say(&[what, " ", name, ": ", error_text(code)], true);
    }

    fn kind(&self, i: usize) -> Kind {
        let item = &self.items[i];
        let name = item.name();
        if name == ".." {
            Kind::Up
        } else if item.dir {
            Kind::Folder
        } else if self.cwd() == "/bin" {
            Kind::Program
        } else if name.ends_with(".sh") {
            Kind::Script
        } else if name.ends_with(".pnt") {
            Kind::Picture
        } else {
            Kind::Text
        }
    }

    /// Reads the folder again, keeping the selection on the same name.
    fn load(&mut self) {
        let mut keep = [0u8; 32];
        let keep_n = match self.current() {
            Some(i) => {
                let n = self.items[i].len as usize;
                keep[..n].copy_from_slice(&self.items[i].name[..n]);
                n
            }
            None => 0,
        };
        self.count = 0;
        if self.cwd() != "/" {
            let mut up = Item { name: [0; 32], len: 2, dir: true, size: 0 };
            up.name[..2].copy_from_slice(b"..");
            self.items[0] = up;
            self.count = 1;
        }
        let mut sig: u32 = 0;
        match File::open(self.cwd(), READ_ONLY) {
            Ok(folder) => {
                let mut e = Entry::new();
                while self.count < MAX_ITEMS && folder.next_entry(&mut e) {
                    let name = e.name().as_bytes();
                    let mut item = Item { name: [0; 32], len: name.len().min(31) as u8, dir: e.is_dir(), size: e.size };
                    item.name[..item.len as usize].copy_from_slice(&name[..item.len as usize]);
                    for &c in name {
                        sig = sig.wrapping_mul(31).wrapping_add(c as u32);
                    }
                    sig = sig.wrapping_mul(31).wrapping_add(e.size).wrapping_add(e.is_dir() as u32);
                    self.items[self.count] = item;
                    self.count += 1;
                }
            }
            Err(code) => {
                let mut space = [0u8; PATH];
                let n = self.cwd_n;
                space[..n].copy_from_slice(&self.cwd[..n]);
                self.fail("Can't open", text_of(&space[..n]), code);
            }
        }
        self.signature = sig;
        self.filter();
        if keep_n > 0 {
            for v in 0..self.shown {
                let i = self.view[v] as usize;
                if &self.items[i].name[..self.items[i].len as usize] == &keep[..keep_n] {
                    self.sel = v;
                }
            }
        }
        self.clamp();
    }

    /// Builds the sorted list of items matching the search.
    fn filter(&mut self) {
        self.shown = 0;
        for i in 0..self.count {
            let name = &self.items[i].name[..self.items[i].len as usize];
            if self.search_n > 0 && (name == b".." || !contains(name, &self.search[..self.search_n])) {
                continue;
            }
            // insertion sort: ".." first, then folders, then by name or size
            let mut at = self.shown;
            while at > 0 && self.before(i, self.view[at - 1] as usize) {
                self.view[at] = self.view[at - 1];
                at -= 1;
            }
            self.view[at] = i as u16;
            self.shown += 1;
        }
        self.clamp();
    }

    fn before(&self, a: usize, b: usize) -> bool {
        let (x, y) = (&self.items[a], &self.items[b]);
        let rank = |i: &Item| if i.name() == ".." { 0 } else if i.dir { 1 } else { 2 };
        if rank(x) != rank(y) {
            return rank(x) < rank(y);
        }
        if self.by_size && x.size != y.size && !x.dir {
            return x.size > y.size;
        }
        less(&x.name[..x.len as usize], &y.name[..y.len as usize])
    }

    fn current(&self) -> Option<usize> {
        if self.sel < self.shown { Some(self.view[self.sel] as usize) } else { None }
    }

    fn current_name(&self, out: &mut [u8; 32]) -> usize {
        match self.current() {
            Some(i) if self.items[i].name() != ".." => {
                let n = self.items[i].len as usize;
                out[..n].copy_from_slice(&self.items[i].name[..n]);
                n
            }
            _ => 0,
        }
    }

    fn list_rows(&self) -> usize {
        let h = if self.preview && !self.side_preview() { (self.h - TOP - ROW) / 2 } else { self.h - TOP - ROW };
        (h / ROW).max(1) as usize
    }

    fn side_preview(&self) -> bool {
        self.w >= 640
    }

    fn list_width(&self) -> i32 {
        if self.preview && self.side_preview() { self.w / 2 } else { self.w }
    }

    fn clamp(&mut self) {
        if self.sel >= self.shown {
            self.sel = self.shown.saturating_sub(1);
        }
        let rows = self.list_rows();
        if self.sel < self.top {
            self.top = self.sel;
        }
        if self.sel >= self.top + rows {
            self.top = self.sel + 1 - rows;
        }
        if self.top + rows > self.shown {
            self.top = self.shown.saturating_sub(rows);
        }
    }

    fn change_dir(&mut self, name: &str) {
        let mut space = [0u8; PATH];
        let new: &str = if name == ".." {
            let cwd = self.cwd();
            let end = cwd.trim_end_matches('/').rfind('/').unwrap_or(0);
            let n = end.max(1);
            space[..n].copy_from_slice(&cwd.as_bytes()[..n]);
            text_of(&space[..n])
        } else {
            self.path_of(name, &mut space)
        };
        let n = new.len();
        let mut copy = [0u8; PATH];
        copy[..n].copy_from_slice(new.as_bytes());
        let came_from = if name == ".." { base_name(self.cwd()) } else { "" };
        let mut from = [0u8; 32];
        let from_n = came_from.len().min(31);
        from[..from_n].copy_from_slice(&came_from.as_bytes()[..from_n]);
        self.cwd[..n].copy_from_slice(&copy[..n]);
        self.cwd_n = n;
        self.search_n = 0;
        self.sel = 0;
        self.top = 0;
        self.pre_for_n = 0;
        self.count = 0;
        self.shown = 0;
        self.load();
        // going up selects the folder we came from
        for v in 0..self.shown {
            let i = self.view[v] as usize;
            if from_n > 0 && &self.items[i].name[..self.items[i].len as usize] == &from[..from_n] {
                self.sel = v;
            }
        }
        self.clamp();
    }

    fn open(&mut self) {
        let Some(i) = self.current() else { return };
        let kind = self.kind(i);
        let mut nb = [0u8; 32];
        let n = self.items[i].len as usize;
        nb[..n].copy_from_slice(&self.items[i].name[..n]);
        let name = text_of(&nb[..n]);
        if kind == Kind::Up || kind == Kind::Folder {
            self.change_dir(name);
            return;
        }
        let mut space = [0u8; PATH];
        let path = self.path_of(name, &mut space);
        let mut command = [0u8; PATH + 8];
        let mut cn = 0;
        let (program, how) = match kind {
            Kind::Program => ("", "a new terminal"),
            Kind::Script => ("sh ", "a new terminal"),
            Kind::Picture => ("paint ", "paint"),
            _ => ("vi ", "vi"),
        };
        for &c in program.as_bytes().iter().chain((if kind == Kind::Program { name } else { path }).as_bytes()) {
            if cn < command.len() {
                command[cn] = c;
                cn += 1;
            }
        }
        let command = text_of(&command[..cn]);
        let ok = match kind {
            Kind::Program | Kind::Script => open_terminal(command),
            _ => spawn_detached(command).is_some(),
        };
        if ok {
            self.say(&["Opened ", name, " in ", how], false);
        } else if kind == Kind::Program || kind == Kind::Script {
            self.say(&["No room for another terminal: close one with Alt+Q"], true);
        } else {
            self.say(&["Couldn't start ", how, ": too many programs running"], true);
        }
    }

    // ---- preview -----------------------------------------------------------

    fn load_preview(&mut self) {
        let mut nb = [0u8; 32];
        let n = self.current_name(&mut nb);
        if n == self.pre_for_n && nb[..n] == self.pre_for[..n] {
            return;
        }
        self.pre_for[..n].copy_from_slice(&nb[..n]);
        self.pre_for_n = n;
        self.pre_n = 0;
        if n == 0 {
            return;
        }
        let Some(i) = self.current() else { return };
        if self.items[i].dir {
            return;
        }
        let mut space = [0u8; PATH];
        let path = self.path_of(text_of(&nb[..n]), &mut space);
        if let Ok(file) = File::open(path, READ_ONLY) {
            while self.pre_n < self.pre.len() {
                match file.read(&mut self.pre[self.pre_n..]) {
                    Ok(0) | Err(_) => break,
                    Ok(k) => self.pre_n += k,
                }
            }
        }
    }

    fn draw_preview(&mut self) {
        let (x0, y0, pw, ph) = if self.side_preview() {
            let lw = self.list_width();
            (lw + 1, TOP, self.w - lw - 1, self.h - TOP - ROW)
        } else {
            let lh = self.list_rows() as i32 * ROW;
            (0, TOP + lh + 1, self.w, self.h - TOP - ROW - lh - 1)
        };
        self.win.fill(x0 - 1, y0, 1, ph, DIM);
        self.win.fill(x0, y0, pw, ph, 0x101317);
        self.load_preview();
        let Some(i) = self.current() else { return };
        let item = self.items[i];
        let kind = self.kind(i);
        let cols = ((pw - 16) / 8).max(1) as usize;
        let rows = ((ph - 8) / 16).max(1) as usize;
        let mut y = y0 + 4;
        let mut line = [0u8; 160];
        if item.dir {
            let mut space = [0u8; PATH];
            let path = self.path_of(item.name(), &mut space);
            let mut files = 0;
            let mut folders = 0;
            if let Ok(f) = File::open(path, READ_ONLY) {
                let mut e = Entry::new();
                while f.next_entry(&mut e) {
                    if e.is_dir() { folders += 1 } else { files += 1 }
                }
            }
            if kind == Kind::Up {
                self.win.text(x0 + 8, y, "The folder above this one", DIM, 0x101317);
                return;
            }
            let mut b = [0u8; 20];
            self.win.text(x0 + 8, y, item.name(), FOLDER, 0x101317);
            y += 20;
            let mut n = 0;
            for s in [num_text(files, &mut b), " files, "] {
                line[n..n + s.len()].copy_from_slice(s.as_bytes());
                n += s.len();
            }
            for s in [num_text(folders, &mut b), " folders"] {
                line[n..n + s.len()].copy_from_slice(s.as_bytes());
                n += s.len();
            }
            self.win.text(x0 + 8, y, text_of(&line[..n]), TEXT, 0x101317);
            return;
        }
        let data = &self.pre[..self.pre_n];
        if kind == Kind::Program || data.iter().take(512).any(|&c| c == 0) {
            let mut s = [0u8; 16];
            let k = size_text(item.size, &mut s);
            self.win.text(x0 + 8, y, item.name(), kind.color(), 0x101317);
            y += 20;
            self.win.text(x0 + 8, y, if kind == Kind::Program { "A program: Enter runs it in a new terminal" } else { "Not text:" }, DIM, 0x101317);
            y += 16;
            self.win.text(x0 + 8, y, text_of(&s[..k]), TEXT, 0x101317);
            return;
        }
        let mut row = 0;
        for raw in data.split(|&c| c == b'\n') {
            if row >= rows {
                break;
            }
            let mut n = 0;
            for &c in raw {
                if n >= cols.min(line.len()) {
                    break;
                }
                if c == b'\t' {
                    while n < cols.min(line.len()) && (n == 0 || n % 4 != 0) {
                        line[n] = b' ';
                        n += 1;
                    }
                    continue;
                }
                line[n] = if (32..127).contains(&c) { c } else { b'.' };
                n += 1;
            }
            self.win.text(x0 + 8, y, text_of(&line[..n]), TEXT, 0x101317);
            y += 16;
            row += 1;
        }
        if self.pre_n == 0 {
            self.win.text(x0 + 8, y, "(empty file)", DIM, 0x101317);
        }
    }

    // ---- drawing -----------------------------------------------------------

    fn icon(&mut self, x: i32, y: i32, kind: Kind) {
        let c = kind.color();
        match kind {
            Kind::Up | Kind::Folder => {
                self.win.fill(x, y + 3, 6, 2, c);
                self.win.fill(x, y + 5, 14, 9, c);
                if kind == Kind::Up {
                    self.win.fill(x + 6, y + 7, 2, 6, BACK);
                    self.win.fill(x + 4, y + 9, 6, 2, BACK);
                }
            }
            _ => {
                self.win.fill(x + 1, y + 1, 9, 14, c);
                self.win.fill(x + 3, y + 4, 5, 1, BACK);
                self.win.fill(x + 3, y + 7, 5, 1, BACK);
                self.win.fill(x + 3, y + 10, 4, 1, BACK);
                self.win.fill(x + 7, y + 1, 3, 3, BACK);
            }
        }
    }

    fn draw(&mut self) {
        let (w, h) = (self.w, self.h);
        self.clamp();
        // path bar
        self.win.fill(0, 0, w, 20, BAR);
        let mut cut = [0u8; PATH];
        let max = ((w - 150) / 8).max(4) as usize;
        let cwd_n = self.cwd_n;
        let shown_path = if cwd_n > max {
            cut[0] = b'.';
            cut[1] = b'.';
            let n = max - 2;
            cut[2..2 + n].copy_from_slice(&self.cwd[cwd_n - n..cwd_n]);
            text_of(&cut[..max])
        } else {
            cut[..cwd_n].copy_from_slice(&self.cwd[..cwd_n]);
            text_of(&cut[..cwd_n])
        };
        self.win.text(8, 2, shown_path, FOLDER, BAR);
        let mut b = [0u8; 20];
        let items = self.count - (self.cwd() != "/") as usize;
        let mut line = [0u8; 40];
        let mut n = 0;
        for s in [num_text(items as i64, &mut b), if items == 1 { " item" } else { " items" }] {
            line[n..n + s.len()].copy_from_slice(s.as_bytes());
            n += s.len();
        }
        self.win.text(w - 8 - n as i32 * 8, 2, text_of(&line[..n]), DIM, BAR);
        // column header, or the search box
        let lw = self.list_width();
        self.win.fill(0, 20, w, 20, BACK);
        if self.search_n > 0 {
            self.win.text(8, 22, "Search:", DIM, BACK);
            let mut s = [0u8; 33];
            let k = self.search_n;
            s[..k].copy_from_slice(&self.search[..k]);
            s[k] = b'_';
            self.win.text(72, 22, text_of(&s[..k + 1]), TEXT, BACK);
        } else {
            self.win.text(28, 22, if self.by_size { "Name" } else { "Name v" }, DIM, BACK);
            let size_label = if self.by_size { "Size v" } else { "Size" };
            let show_kind = lw >= 360;
            let size_right = if show_kind { lw - 8 - 9 * 8 } else { lw - 8 };
            self.win.text(size_right - size_label.len() as i32 * 8, 22, size_label, DIM, BACK);
            if show_kind {
                self.win.text(lw - 8 - 7 * 8, 22, "Kind", DIM, BACK);
            }
        }
        self.win.fill(0, TOP - 2, lw, 1, 0x2C313A);
        // rows
        let rows = self.list_rows();
        let show_kind = lw >= 360;
        let size_right = if show_kind { lw - 8 - 9 * 8 } else { lw - 8 };
        let name_cols = (((size_right - 10 * 8) - 28) / 8).max(4) as usize;
        for r in 0..rows {
            let y = TOP + r as i32 * ROW;
            let v = self.top + r;
            let selected = v == self.sel && v < self.shown;
            let bg = if selected { SELECT } else { BACK };
            self.win.fill(0, y, lw, ROW, bg);
            if v >= self.shown {
                continue;
            }
            let i = self.view[v] as usize;
            let item = self.items[i];
            let kind = self.kind(i);
            self.icon(6, y + 1, kind);
            let name = item.name();
            let nm = if name.len() > name_cols { &name[..name_cols] } else { name };
            let cut_mark = self.clip_n > 0 && self.clip_cut && self.is_clip(name);
            self.win.text(28, y + 1, nm, if cut_mark { DIM } else if kind == Kind::Folder || kind == Kind::Up { FOLDER } else { TEXT }, bg);
            if !item.dir {
                let mut s = [0u8; 16];
                let k = size_text(item.size, &mut s);
                self.win.text(size_right - k as i32 * 8, y + 1, text_of(&s[..k]), DIM, bg);
            }
            if show_kind {
                self.win.text(lw - 8 - 7 * 8, y + 1, kind.label(), kind.color(), bg);
            }
        }
        if self.shown == 0 && self.search_n > 0 {
            self.win.text(8, TOP + 2, "Nothing matches. Backspace edits, Esc clears.", DIM, BACK);
        }
        let used = TOP + rows as i32 * ROW;
        if !self.preview || self.side_preview() {
            self.win.fill(0, used, lw, h - ROW - used, BACK);
        }
        if self.preview {
            self.draw_preview();
        }
        self.draw_status();
        if self.mode == Mode::Menu {
            self.draw_menu();
        }
        self.win.flush();
    }

    fn is_clip(&self, name: &str) -> bool {
        let clip = text_of(&self.clip[..self.clip_n]);
        let mut space = [0u8; PATH];
        self.path_of(name, &mut space) == clip
    }

    fn draw_status(&mut self) {
        let (w, y) = (self.w, self.h - ROW);
        self.win.fill(0, y, w, ROW, BAR);
        let mut line = [0u8; 160];
        let mut n = 0;
        let mut add = |s: &[u8], n: &mut usize| {
            for &c in s {
                if *n < line.len() {
                    line[*n] = c;
                    *n += 1;
                }
            }
        };
        let target = &self.target[..self.target_n];
        let (color, prompt) = match self.mode {
            Mode::NewFile | Mode::NewFolder | Mode::Rename => {
                add(match self.mode {
                    Mode::NewFile => b"New file name: ".as_slice(),
                    Mode::NewFolder => b"New folder name: ",
                    _ => b"Rename to: ",
                }, &mut n);
                add(&self.input[..self.input_n], &mut n);
                add(b"_   (Enter to finish, Esc to cancel)", &mut n);
                (TEXT, true)
            }
            Mode::ConfirmDelete => {
                add(b"Delete ", &mut n);
                add(target, &mut n);
                add(b"? Press y to delete, any other key to keep it", &mut n);
                (ERROR, true)
            }
            Mode::ConfirmDeleteAll => {
                add(b"Folder ", &mut n);
                add(target, &mut n);
                add(b" isn't empty. Delete it and everything in it? y/n", &mut n);
                (ERROR, true)
            }
            _ => {
                if self.message_n > 0 {
                    add(&self.message[..self.message_n], &mut n);
                    (if self.message_error { ERROR } else { PROGRAM }, false)
                } else {
                    let cols = ((self.w - 16) / 8).max(1) as usize;
                    let hints: [&[u8]; 3] = [
                        b"Enter open  Space preview  type to search  Ctrl+N/D new file/folder  Ctrl+R rename  Del delete  Ctrl+C/X/V copy/cut/paste",
                        b"Enter open  Space preview  type to search  Right-click: more",
                        b"Enter open  Right-click: more",
                    ];
                    let hint = hints.iter().find(|h| h.len() <= cols).unwrap_or(&hints[2]);
                    add(hint, &mut n);
                    (DIM, false)
                }
            }
        };
        let _ = prompt;
        let cols = ((w - 16) / 8).max(1) as usize;
        self.win.text(8, y + 1, text_of(&line[..n.min(cols)]), color, BAR);
    }

    fn menu_rect(&self) -> (i32, i32, i32, i32) {
        let (mw, mh) = (14 * 8 + 16, MENU.len() as i32 * ROW + 8);
        let x = self.menu_x.min(self.w - mw).max(0);
        let y = self.menu_y.min(self.h - mh).max(0);
        (x, y, mw, mh)
    }

    fn menu_enabled(&self, k: usize) -> bool {
        let item = self.current().filter(|&i| self.items[i].name() != "..");
        match MENU[k] {
            "Paste" => self.clip_n > 0,
            "New file" | "New folder" => true,
            "Open" => self.current().is_some(),
            _ => item.is_some(),
        }
    }

    fn draw_menu(&mut self) {
        let (x, y, mw, mh) = self.menu_rect();
        self.win.fill(x + 3, y + 3, mw, mh, 0x0A0B0E); // shadow
        self.win.fill(x, y, mw, mh, MENU_BACK);
        self.win.fill(x, y, mw, 1, DIM);
        self.win.fill(x, y + mh - 1, mw, 1, DIM);
        self.win.fill(x, y, 1, mh, DIM);
        self.win.fill(x + mw - 1, y, 1, mh, DIM);
        for (k, label) in MENU.iter().enumerate() {
            let ry = y + 4 + k as i32 * ROW;
            let on = self.menu_enabled(k);
            let bg = if k == self.menu_sel && on { SELECT } else { MENU_BACK };
            self.win.fill(x + 2, ry, mw - 4, ROW, bg);
            self.win.text(x + 10, ry + 1, label, if on { TEXT } else { DIM }, bg);
        }
    }

    // ---- actions -----------------------------------------------------------

    fn start_prompt(&mut self, mode: Mode) {
        let mut nb = [0u8; 32];
        let n = self.current_name(&mut nb);
        if (mode == Mode::Rename || mode == Mode::ConfirmDelete) && n == 0 {
            self.say(&["Pick a file or folder first"], true);
            return;
        }
        self.target[..n].copy_from_slice(&nb[..n]);
        self.target_n = n;
        self.input_n = 0;
        if mode == Mode::Rename {
            self.input[..n].copy_from_slice(&nb[..n]);
            self.input_n = n;
        }
        self.message_n = 0;
        self.mode = mode;
    }

    fn select_name(&mut self, name: &[u8]) {
        for v in 0..self.shown {
            let i = self.view[v] as usize;
            if &self.items[i].name[..self.items[i].len as usize] == name {
                self.sel = v;
            }
        }
        self.clamp();
    }

    fn finish_prompt(&mut self) {
        let mode = self.mode;
        self.mode = Mode::Browse;
        let mut nb = [0u8; 32];
        let n = self.input_n;
        nb[..n].copy_from_slice(&self.input[..n]);
        let name = text_of(&nb[..n]);
        if !good_name(&nb[..n]) {
            self.say(&["Names need 1-31 letters, with no spaces or /"], true);
            return;
        }
        let mut space = [0u8; PATH];
        let path = self.path_of(name, &mut space);
        let result = match mode {
            Mode::NewFile => {
                if stat(path).is_ok() {
                    Err(2)
                } else {
                    File::open(path, WRITE_ONLY | CREATE).map(|_| ())
                }
            }
            Mode::NewFolder => make_dir(path),
            _ => {
                let mut old = [0u8; PATH];
                let t = text_of(&self.target[..self.target_n]);
                let mut tb = [0u8; 32];
                tb[..t.len()].copy_from_slice(t.as_bytes());
                let from = self.path_of(text_of(&tb[..t.len()]), &mut old);
                if from == path {
                    Ok(())
                } else if stat(path).is_ok() {
                    Err(2)
                } else {
                    rename(from, path)
                }
            }
        };
        match result {
            Ok(()) => {
                self.say(&[match mode { Mode::NewFile => "Made file ", Mode::NewFolder => "Made folder ", _ => "Renamed to " }, name], false);
                self.search_n = 0;
                self.load();
                self.select_name(&nb[..n]);
            }
            Err(code) => self.fail(match mode { Mode::NewFile | Mode::NewFolder => "Can't make", _ => "Can't rename to" }, name, code),
        }
    }

    fn delete(&mut self, everything: bool) {
        let mut tb = [0u8; 32];
        let n = self.target_n;
        tb[..n].copy_from_slice(&self.target[..n]);
        let name = text_of(&tb[..n]);
        let mut space = [0u8; PATH];
        let path = self.path_of(name, &mut space);
        match remove(path, everything) {
            Ok(()) => {
                self.mode = Mode::Browse;
                self.say(&["Deleted ", name], false);
                if self.clip_n > 0 && self.is_clip(name) {
                    self.clip_n = 0;
                }
                self.pre_for_n = 0;
                self.load();
            }
            Err(5) if !everything => self.mode = Mode::ConfirmDeleteAll,
            Err(code) => {
                self.mode = Mode::Browse;
                self.fail("Can't delete", name, code);
            }
        }
    }

    fn copy_to_clip(&mut self, cut: bool) {
        let mut nb = [0u8; 32];
        let n = self.current_name(&mut nb);
        if n == 0 {
            self.say(&["Pick a file or folder first"], true);
            return;
        }
        let mut space = [0u8; PATH];
        let path = self.path_of(text_of(&nb[..n]), &mut space);
        let k = path.len();
        self.clip[..k].copy_from_slice(path.as_bytes());
        self.clip_n = k;
        self.clip_cut = cut;
        self.say(&[if cut { "Cut " } else { "Copied " }, text_of(&nb[..n]), ": open a folder and press Ctrl+V to paste"], false);
    }

    fn paste(&mut self) {
        if self.clip_n == 0 {
            self.say(&["Nothing to paste: copy (Ctrl+C) or cut (Ctrl+X) something first"], true);
            return;
        }
        let mut cb = [0u8; PATH];
        let cn = self.clip_n;
        cb[..cn].copy_from_slice(&self.clip[..cn]);
        let from = text_of(&cb[..cn]);
        let name = base_name(from);
        let cwd = self.cwd();
        // a folder can't go inside itself
        if cwd == from || (cwd.starts_with(from) && cwd.as_bytes().get(from.len()) == Some(&b'/')) {
            self.say(&["Can't put a folder inside itself"], true);
            return;
        }
        let mut nb = [0u8; 32];
        let mut space = [0u8; PATH];
        let free = self.free_name(name, &mut nb);
        let Some(target_n) = free else {
            self.say(&["Can't paste ", name, ": too many copies already"], true);
            return;
        };
        let target = text_of(&nb[..target_n]);
        let to = join_path(self.cwd(), target, &mut space);
        let mut tb = [0u8; PATH];
        let tn = to.len();
        tb[..tn].copy_from_slice(to.as_bytes());
        let to = text_of(&tb[..tn]);
        if self.clip_cut {
            let parent_end = from.rfind('/').unwrap_or(0).max(1);
            if &from[..parent_end] == self.cwd() {
                self.say(&[name, " is already in this folder"], false);
                return;
            }
            match rename(from, to) {
                Ok(()) => {
                    self.clip_n = 0;
                    self.say(&["Moved ", name, " here"], false);
                }
                Err(code) => return self.fail("Can't move", name, code),
            }
        } else {
            match copy_any(from, to) {
                Ok(()) => self.say(&["Copied ", name, " here", if target == name { "" } else { " as " }, if target == name { "" } else { target }], false),
                Err(code) => {
                    self.load();
                    return self.fail("Can't copy", name, code);
                }
            }
        }
        self.search_n = 0;
        self.load();
        self.select_name(&nb[..target_n]);
    }

    /// `name`, or name-copy, name-copy2... if that is taken here.
    fn free_name(&self, name: &str, out: &mut [u8; 32]) -> Option<usize> {
        let (stem, ext) = match name.rfind('.') {
            Some(d) if d > 0 => (&name[..d], &name[d..]),
            _ => (name, ""),
        };
        for k in 0..10 {
            let mut n = 0;
            let mut b = [0u8; 20];
            let suffix = match k {
                0 => "",
                1 => "-copy",
                _ => "-copy",
            };
            let number = if k >= 2 { num_text(k as i64, &mut b) } else { "" };
            let extra = suffix.len() + number.len() + ext.len();
            if extra >= 31 {
                return None;
            }
            let stem_n = stem.len().min(31 - extra);
            for part in [&stem.as_bytes()[..stem_n], suffix.as_bytes(), number.as_bytes(), ext.as_bytes()] {
                out[n..n + part.len()].copy_from_slice(part);
                n += part.len();
            }
            let mut space = [0u8; PATH];
            let path = self.path_of(text_of(&out[..n]), &mut space);
            if stat(path).is_err() {
                return Some(n);
            }
        }
        None
    }

    fn menu_pick(&mut self, k: usize) {
        self.mode = Mode::Browse;
        if !self.menu_enabled(k) {
            return;
        }
        match MENU[k] {
            "Open" => self.open(),
            "Preview" => {
                self.preview = true;
                self.pre_for_n = 0;
            }
            "Rename" => self.start_prompt(Mode::Rename),
            "Delete" => self.start_prompt(Mode::ConfirmDelete),
            "Copy" => self.copy_to_clip(false),
            "Cut" => self.copy_to_clip(true),
            "Paste" => self.paste(),
            "New file" => self.start_prompt(Mode::NewFile),
            _ => self.start_prompt(Mode::NewFolder),
        }
    }

    // ---- input -------------------------------------------------------------

    fn key(&mut self, k: u16) {
        match self.mode {
            Mode::NewFile | Mode::NewFolder | Mode::Rename => {
                match k {
                    ESC => self.mode = Mode::Browse,
                    ENTER => self.finish_prompt(),
                    BACKSPACE => self.input_n = self.input_n.saturating_sub(1),
                    32..=126 if self.input_n < 31 => {
                        self.input[self.input_n] = k as u8;
                        self.input_n += 1;
                    }
                    _ => {}
                }
                return;
            }
            Mode::ConfirmDelete | Mode::ConfirmDeleteAll => {
                if k == b'y' as u16 || k == b'Y' as u16 {
                    self.delete(self.mode == Mode::ConfirmDeleteAll);
                } else {
                    self.mode = Mode::Browse;
                    self.say(&["Kept it"], false);
                }
                return;
            }
            Mode::Menu => {
                match k {
                    ESC => self.mode = Mode::Browse,
                    KEY_UP => self.menu_sel = (self.menu_sel + MENU.len() - 1) % MENU.len(),
                    KEY_DOWN => self.menu_sel = (self.menu_sel + 1) % MENU.len(),
                    ENTER => self.menu_pick(self.menu_sel),
                    _ => {}
                }
                return;
            }
            Mode::Browse => {}
        }
        self.message_n = 0;
        let page = self.list_rows().saturating_sub(1).max(1);
        match k {
            KEY_UP => self.sel = self.sel.saturating_sub(1),
            KEY_DOWN => self.sel = (self.sel + 1).min(self.shown.saturating_sub(1)),
            KEY_PAGE_UP => self.sel = self.sel.saturating_sub(page),
            KEY_PAGE_DOWN => self.sel = (self.sel + page).min(self.shown.saturating_sub(1)),
            KEY_HOME => self.sel = 0,
            KEY_END => self.sel = self.shown.saturating_sub(1),
            ENTER => self.open(),
            KEY_RIGHT => {
                if let Some(i) = self.current() {
                    if self.items[i].dir {
                        self.open();
                    }
                }
            }
            KEY_LEFT => {
                if self.cwd() != "/" {
                    self.change_dir("..");
                }
            }
            BACKSPACE => {
                if self.search_n > 0 {
                    self.search_n -= 1;
                    self.filter();
                } else if self.cwd() != "/" {
                    self.change_dir("..");
                }
            }
            ESC => {
                if self.search_n > 0 {
                    self.search_n = 0;
                    self.filter();
                } else {
                    self.preview = false;
                }
            }
            KEY_DELETE => self.start_prompt(Mode::ConfirmDelete),
            3 => self.copy_to_clip(false),   // Ctrl+C
            24 => self.copy_to_clip(true),   // Ctrl+X
            22 => self.paste(),              // Ctrl+V
            14 => self.start_prompt(Mode::NewFile),   // Ctrl+N
            4 => self.start_prompt(Mode::NewFolder),  // Ctrl+D
            18 => self.start_prompt(Mode::Rename),    // Ctrl+R
            12 => self.load(),                        // Ctrl+L
            19 => {
                // Ctrl+S: sort by name or size
                self.by_size = !self.by_size;
                self.filter();
                self.say(&[if self.by_size { "Sorted by size" } else { "Sorted by name" }], false);
            }
            32 if self.search_n == 0 => {
                self.preview = !self.preview;
                self.pre_for_n = 0;
            }
            33..=126 | 32 => {
                if self.search_n < self.search.len() {
                    self.search[self.search_n] = k as u8;
                    self.search_n += 1;
                    self.sel = 0;
                    self.top = 0;
                    self.filter();
                    // prefer an exact start-of-name match
                    for v in 0..self.shown {
                        let i = self.view[v] as usize;
                        let name = &self.items[i].name[..self.items[i].len as usize];
                        if name.len() >= self.search_n && name.iter().zip(&self.search[..self.search_n]).all(|(a, b)| lower(*a) == lower(*b)) {
                            self.sel = v;
                            break;
                        }
                    }
                }
            }
            _ => {}
        }
        self.clamp();
    }

    fn row_at(&self, x: i32, y: i32) -> Option<usize> {
        if x >= self.list_width() || y < TOP {
            return None;
        }
        let r = ((y - TOP) / ROW) as usize;
        if r >= self.list_rows() {
            return None;
        }
        let v = self.top + r;
        if v < self.shown { Some(v) } else { None }
    }

    fn mouse_down(&mut self, x: i32, y: i32, buttons: u32) {
        if self.mode == Mode::Menu {
            let (mx, my, mw, mh) = self.menu_rect();
            self.mode = Mode::Browse;
            if x >= mx && x < mx + mw && y >= my + 4 && y < my + mh - 4 {
                let k = ((y - my - 4) / ROW) as usize;
                if k < MENU.len() {
                    self.menu_pick(k);
                }
            }
            return;
        }
        if self.mode != Mode::Browse {
            return; // finish the prompt first
        }
        self.message_n = 0;
        // the column header sorts
        if y >= 20 && y < TOP && self.search_n == 0 && x < self.list_width() {
            let lw = self.list_width();
            let size_right = if lw >= 360 { lw - 8 - 9 * 8 } else { lw - 8 };
            self.by_size = x > size_right - 10 * 8 && x <= size_right + 8;
            self.filter();
            return;
        }
        let row = self.row_at(x, y);
        if let Some(v) = row {
            self.sel = v;
        }
        if buttons & 2 != 0 {
            self.mode = Mode::Menu;
            self.menu_x = x;
            self.menu_y = y;
            self.menu_sel = 0;
            return;
        }
        if let Some(v) = row {
            let now = time_ms();
            if v == self.last_click_row && now.wrapping_sub(self.last_click) < 500 {
                self.last_click = 0;
                self.open();
                return;
            }
            self.last_click = now;
            self.last_click_row = v;
        }
    }
}

/// Copies a file, or a folder with everything in it.
fn copy_any(from: &str, to: &str) -> Result<(), Error> {
    let info = stat(from)?;
    if !info.is_dir() {
        let src = File::open(from, READ_ONLY)?;
        let dst = File::open(to, WRITE_ONLY | CREATE | TRUNCATE)?;
        let mut buffer = [0u8; 2048];
        loop {
            let n = src.read(&mut buffer)?;
            if n == 0 {
                return Ok(());
            }
            dst.write(&buffer[..n])?;
        }
    }
    make_dir(to)?;
    let folder = File::open(from, READ_ONLY)?;
    let mut e = Entry::new();
    while folder.next_entry(&mut e) {
        let mut a = [0u8; PATH];
        let mut b = [0u8; PATH];
        let child_from = join_path(from, e.name(), &mut a);
        let child_to = join_path(to, e.name(), &mut b);
        copy_any(child_from, child_to)?;
    }
    Ok(())
}

fn main(args: Args) -> i32 {
    let Some(win) = Window::open() else {
        eprint("files: needs the desktop (and a free tile); try ls or tree instead\n");
        return 1;
    };
    let Some(mem) = alloc(MAX_ITEMS * core::mem::size_of::<Item>()) else {
        eprint("files: not enough memory\n");
        return 1;
    };
    let items = unsafe { core::slice::from_raw_parts_mut(mem.as_mut_ptr() as *mut Item, MAX_ITEMS) };
    let Some(pre) = alloc(PREVIEW_BYTES) else {
        eprint("files: not enough memory\n");
        return 1;
    };
    let mut b = Browser {
        win,
        w: 0,
        h: 0,
        items,
        count: 0,
        view: [0; MAX_ITEMS],
        shown: 0,
        sel: 0,
        top: 0,
        cwd: [0; PATH],
        cwd_n: 0,
        search: [0; 32],
        search_n: 0,
        by_size: false,
        preview: false,
        pre,
        pre_n: 0,
        pre_for: [0; 32],
        pre_for_n: 0,
        mode: Mode::Browse,
        input: [0; 32],
        input_n: 0,
        target: [0; 32],
        target_n: 0,
        message: [0; 96],
        message_n: 0,
        message_error: false,
        clip: [0; PATH],
        clip_n: 0,
        clip_cut: false,
        menu_x: 0,
        menu_y: 0,
        menu_sel: 0,
        last_click: 0,
        last_click_row: usize::MAX,
        signature: 0,
    };
    // start in the folder given, else where we were started
    let mut space = [0u8; PATH];
    let start = if args.len() > 1 {
        let mut here = [0u8; PATH];
        let cwd = current_dir(&mut here);
        let mut joined = [0u8; PATH];
        let p = join_path(cwd, args.get(1), &mut joined);
        let n = p.len();
        space[..n].copy_from_slice(p.as_bytes());
        n
    } else {
        let cwd = current_dir(&mut space);
        cwd.len()
    };
    let start_path = text_of(&space[..start]);
    match stat(start_path) {
        Ok(e) if e.is_dir() => {}
        _ => {
            print("files: no such folder: ");
            print(start_path);
            print("\n");
            return 1;
        }
    }
    // tidy the path: no trailing slash except for "/"
    let mut n = start;
    while n > 1 && space[n - 1] == b'/' {
        n -= 1;
    }
    b.cwd[..n].copy_from_slice(&space[..n]);
    b.cwd_n = n;
    b.load();
    loop {
        match b.win.event(2000) {
            None => {
                // something else may have changed the folder: look again
                let old = b.signature;
                let shown = b.count;
                b.load();
                if b.signature != old || b.count != shown {
                    if b.w > 0 {
                        b.draw();
                    }
                }
                continue;
            }
            Some(Event::Redraw(w, h)) => {
                b.w = w;
                b.h = h;
            }
            Some(Event::Key(k)) => b.key(k),
            Some(Event::MouseDown(x, y, buttons)) => b.mouse_down(x, y, buttons),
            Some(Event::Close) => return 0,
            Some(_) => continue,
        }
        if b.w > 0 {
            b.draw();
        }
    }
}
