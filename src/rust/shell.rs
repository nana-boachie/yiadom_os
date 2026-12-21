//! The shell (src/shell.h): the line editor with history, Tab completion and
//! the AI's guesses; $variables; quotes, pipes, < > >> and &; scripts.
//!
//! Each terminal runs its own shell, so the shell's state lives in its
//! terminal (console_shell). Output goes through the C kprintf, so the
//! wording stays exactly as it was.
use crate::c::{self, cstr, kprintf, Node, Pipe, CaptureFn};
use crate::commands::{self, Args, Command};
use crate::fs;
use core::ffi::{c_char, c_void, CStr};
use core::ptr::{null, null_mut};

const LINE_MAX: usize = 128;
const ARG_MAX: usize = 16;
const HISTORY: usize = 16;
const MAX_MATCHES: usize = 64;
const MAX_VARS: usize = 16;
const VAR_NAME: usize = 16;
const VAR_VALUE: usize = 64;
const EXPANDED_MAX: usize = 256;
const MAX_STAGES: usize = 6;
const MAX_DEPTH: u32 = 4;
const NAME_MAX: usize = 32;

const PROMPT_COLOR: u8 = 0x0A;
const PATH_COLOR: u8 = 0x0B;
const HINT_COLOR: u8 = 0x08;

const KEY_UP: i32 = 0x80;
const KEY_DOWN: i32 = 0x81;
const KEY_LEFT: i32 = 0x82;
const KEY_RIGHT: i32 = 0x83;
const KEY_HOME: i32 = 0x84;
const KEY_END: i32 = 0x85;
const KEY_DELETE: i32 = 0x86;

const FS_OK: i32 = 0;
const FS_NOT_FOUND: i32 = 1;
const FS_IS_DIR: i32 = 4;
const FS_NO_MEMORY: i32 = 7;

struct Var {
    name: [u8; VAR_NAME], // NUL-terminated; empty = a free slot
    value: [u8; VAR_VALUE],
}

struct State {
    cwd: *mut Node,
    history: [[u8; LINE_MAX]; HISTORY],
    history_total: u32, // commands ever entered
    vars: [Var; MAX_VARS],
    builtin_status: i32,
    last_status: i32, // $?
    script_argc: usize,
    script_argv: *const *mut c_char, // $0..$9 inside a script
    script_depth: u32,
    script_exit: bool,
}

/// The calling terminal's shell. Never held across a call that may run
/// other commands: scripts run lines inside lines.
unsafe fn state() -> &'static mut State {
    &mut *(c::console_shell() as *mut State)
}

/// Bytes up to the NUL.
fn until_nul(bytes: &[u8]) -> &[u8] {
    &bytes[..bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len())]
}

/// Copies `from` into `to` as a C string, cut to fit.
fn copy_c(to: &mut [u8], from: &[u8]) -> usize {
    let n = from.len().min(to.len() - 1);
    to[..n].copy_from_slice(&from[..n]);
    to[n] = 0;
    n
}

fn ptr(bytes: &[u8]) -> *const c_char {
    bytes.as_ptr() as *const c_char
}

// ---- for the commands ---------------------------------------------------------

pub unsafe fn cwd() -> *mut Node {
    state().cwd
}

pub unsafe fn set_cwd(node: *mut Node) {
    state().cwd = node;
}

pub unsafe fn set_status(status: i32) {
    state().builtin_status = status;
}

pub unsafe fn history_size() -> u32 {
    state().history_total.min(HISTORY as u32)
}

pub unsafe fn history_first_number() -> u32 {
    state().history_total - history_size() + 1
}

pub unsafe fn history_get(index: u32) -> *const c_char {
    let s = state();
    ptr(&s.history[((s.history_total - history_size() + index) as usize) % HISTORY])
}

unsafe fn history_add(line: &[u8]) {
    let size = history_size();
    if size != 0 && cstr(history_get(size - 1)) == line {
        return;
    }
    let s = state();
    copy_c(&mut s.history[s.history_total as usize % HISTORY], line);
    s.history_total += 1;
}

fn screen_width() -> usize {
    let (mut columns, mut rows) = (0u32, 0u32);
    unsafe { c::console_size(&mut columns, &mut rows) };
    columns as usize
}

// ---- prompt and line editor ---------------------------------------------------

unsafe fn print_prompt() {
    let mut path = [0u8; 256];
    fs::fs_path(cwd(), path.as_mut_ptr() as *mut c_char, path.len());
    let length = until_nul(&path).len();
    let shown = if length > 40 { length - 37 } else { 0 };
    let saved = c::console_get_color();
    c::console_set_color(PROMPT_COLOR);
    c::console_write(c"yiadom:".as_ptr());
    c::console_set_color(PATH_COLOR);
    if shown != 0 {
        c::console_write(c"...".as_ptr());
    }
    c::console_write(ptr(&path[shown..]));
    c::console_set_color(PROMPT_COLOR);
    c::console_write(c"> ".as_ptr());
    c::console_set_color(saved);
}

struct Editor {
    line: [u8; LINE_MAX],
    length: usize,
    cursor: usize,
    max: usize,
    base: u32,
    drawn: usize,       // cells drawn after base, hint included
    hint_length: usize, // the AI's guess, shown in grey after the line
    hint: [u8; LINE_MAX],
}

/// `count` spaces as a C string.
fn spaces(text: &mut [u8; c::MAX_COLUMNS + 1], count: usize) -> *const c_char {
    let n = count.min(c::MAX_COLUMNS);
    text[..n].fill(b' ');
    text[n] = 0;
    ptr(text)
}

impl Editor {
    unsafe fn redraw(&mut self) {
        let mut text = [0u8; c::MAX_COLUMNS + 1];
        copy_c(&mut text, &self.line[..self.length.min(screen_width())]);
        c::console_draw(self.base, ptr(&text), self.base + self.cursor as u32);

        let mut hint = 0;
        if self.cursor == self.length && self.max > self.length {
            let capacity = (self.max - self.length + 1) as u32;
            hint = crate::ai::ai_suggest(self.line.as_ptr(), self.length as u32, self.hint.as_mut_ptr(), capacity) as usize;
        }
        self.hint[hint] = 0;
        self.hint_length = hint;
        c::console_draw_color(self.base + self.length as u32, ptr(&self.hint), HINT_COLOR);

        let end = self.length + hint;
        let rest = spaces(&mut text, self.drawn.saturating_sub(end));
        c::console_draw_color(self.base + end as u32, rest, c::console_get_color());
        self.drawn = end;
    }

    /// Takes the grey guess off the screen, as the line is finished.
    unsafe fn clear_hint(&mut self) {
        let mut text = [0u8; c::MAX_COLUMNS + 1];
        let rest = spaces(&mut text, self.drawn.saturating_sub(self.length));
        c::console_draw_color(self.base + self.length as u32, rest, c::console_get_color());
        self.drawn = self.length;
        self.hint_length = 0;
    }

    unsafe fn replace(&mut self, text: &[u8]) {
        let n = text.len().min(self.max);
        self.line[..n].copy_from_slice(&text[..n]);
        self.length = n;
        self.cursor = n;
        self.redraw();
    }

    unsafe fn insert(&mut self, text: &[u8]) {
        let count = text.len().min(self.max - self.length);
        if count == 0 {
            return;
        }
        self.line.copy_within(self.cursor..self.length, self.cursor + count);
        self.line[self.cursor..self.cursor + count].copy_from_slice(&text[..count]);
        self.length += count;
        self.cursor += count;
        self.redraw();
    }

    unsafe fn delete_at(&mut self, at: usize) {
        self.line.copy_within(at + 1..self.length, at);
        self.length -= 1;
        self.redraw();
    }

    unsafe fn place_cursor(&self) {
        c::console_set_column(self.base + self.cursor as u32);
    }

    /// Prints the prompt again with the current text, after output such as
    /// a list of completions.
    unsafe fn reprint(&mut self) {
        print_prompt();
        self.drawn = 0;
        self.base = c::console_column();
        self.max = (screen_width() - 1).saturating_sub(self.base as usize).min(LINE_MAX - 1);
        self.length = self.length.min(self.max);
        self.cursor = self.cursor.min(self.length);
        self.redraw();
    }

    /// Ends the line on screen and in the serial log.
    unsafe fn finish(&mut self) {
        self.clear_hint();
        c::console_set_column(self.base + self.length as u32);
        for &b in &self.line[..self.length] {
            c::serial_putc(b as c_char);
        }
    }
}

// ---- tab completion -------------------------------------------------------------

struct Matches {
    names: [[u8; NAME_MAX + 2]; MAX_MATCHES], // NUL-terminated, folders end in /
    count: usize,
}

// Large: kept off the task stack.
static mut MATCHES: Matches = Matches { names: [[0; NAME_MAX + 2]; MAX_MATCHES], count: 0 };

impl Matches {
    fn add(&mut self, name: &[u8], folder: bool) {
        if self.count == MAX_MATCHES {
            return;
        }
        let slot = &mut self.names[self.count];
        let n = copy_c(&mut slot[..NAME_MAX], name);
        if folder {
            slot[n] = b'/';
            slot[n + 1] = 0;
        }
        self.count += 1;
    }

    fn name(&self, i: usize) -> &[u8] {
        until_nul(&self.names[i])
    }
}

unsafe fn node_name(node: *const Node) -> &'static [u8] {
    until_nul(&(*node).name)
}

unsafe fn complete(e: &mut Editor) {
    let mut start = e.cursor;
    while start > 0 && e.line[start - 1] != b' ' {
        start -= 1;
    }
    let first_word = e.line[..start].iter().all(|&b| b == b' ');
    let mut word = [0u8; LINE_MAX];
    let word_length = copy_c(&mut word, &e.line[start..e.cursor]);
    let typed_word = &word[..word_length];

    let m = &mut *core::ptr::addr_of_mut!(MATCHES);
    m.count = 0;
    let mut prefix: &[u8] = typed_word;

    if first_word {
        for command in commands::COMMANDS.iter() {
            if command.name.to_bytes().starts_with(typed_word) {
                m.add(command.name.to_bytes(), false);
            }
        }
        let bin = fs::fs_lookup(cwd(), c"/bin".as_ptr());
        let mut node = if bin.is_null() { null_mut() } else { (*bin).children };
        while !node.is_null() {
            if (*node).is_dir == 0 && node_name(node).starts_with(typed_word) {
                m.add(node_name(node), false);
            }
            node = (*node).next;
        }
    } else {
        let dir = match typed_word.iter().rposition(|&b| b == b'/') {
            Some(slash) => {
                let mut folder = [0u8; LINE_MAX];
                copy_c(&mut folder, &typed_word[..=slash]);
                prefix = &typed_word[slash + 1..];
                fs::fs_lookup(cwd(), ptr(&folder))
            }
            None => cwd(),
        };
        if !dir.is_null() && (*dir).is_dir != 0 {
            let mut node = (*dir).children;
            while !node.is_null() {
                if node_name(node).starts_with(prefix) {
                    m.add(node_name(node), (*node).is_dir != 0);
                }
                node = (*node).next;
            }
        }
    }
    if m.count == 0 {
        return;
    }

    // Extend the word by the prefix that all matches share.
    let typed = prefix.len();
    let mut common = m.name(0).len();
    for i in 1..m.count {
        let (a, b) = (m.name(0), m.name(i));
        common = a.iter().zip(b).take(common).take_while(|(x, y)| x == y).count();
    }
    let ends_in_slash = common > 0 && m.names[0][common - 1] == b'/';
    if common > typed {
        let mut extra = [0u8; NAME_MAX + 2];
        let n = copy_c(&mut extra, &m.names[0][typed..common]);
        e.insert(&extra[..n]);
        if m.count == 1 && !ends_in_slash {
            e.insert(b" ");
        }
        return;
    }
    if m.count == 1 {
        if !ends_in_slash {
            e.insert(b" ");
        }
        return;
    }

    c::console_putc(b'\n' as c_char);
    for i in 0..m.count {
        let last = i % 4 == 3 || i + 1 == m.count;
        kprintf(c"%-19s%s".as_ptr(), ptr(&m.names[i]), if last { c"\n".as_ptr() } else { c" ".as_ptr() });
    }
    e.reprint();
}

extern "C" fn news_or_closing() -> i32 {
    unsafe { (c::process_has_news() != 0 || c::console_closing() != 0) as i32 }
}

/// Reads a line into `out` (NUL-terminated); returns its length.
unsafe fn read_line(out: &mut [u8; LINE_MAX]) -> usize {
    let mut e = Editor { line: [0; LINE_MAX], length: 0, cursor: 0, max: 0, base: 0, drawn: 0, hint_length: 0, hint: [0; LINE_MAX] };
    e.reprint();

    let mut seen = c::console_output_count();
    let size = history_size();
    let mut browse = size; // == size means the new line
    let mut draft = [0u8; LINE_MAX];
    let mut draft_length = 0;

    loop {
        let key = c::keyboard_getkey_or(news_or_closing);
        if c::console_closing() != 0 {
            out[0] = 0;
            return 0;
        }
        if key < 0 {
            // A background program ended or wants the keyboard. Unless
            // something already printed below the prompt, finish its line.
            if c::console_output_count() == seen {
                c::console_set_column(e.base + e.length as u32);
            }
            if c::console_column() != 0 {
                c::console_putc(b'\n' as c_char);
            }
            c::process_report();
            e.reprint();
            seen = c::console_output_count();
            continue;
        }
        if c::console_output_count() != seen {
            // Another task printed while we waited: start a fresh prompt
            // below its output.
            if c::console_column() != 0 {
                c::console_putc(b'\n' as c_char);
            }
            e.reprint();
        }
        match key {
            10 => {
                e.finish();
                c::console_putc(b'\n' as c_char);
                return copy_c(out, &e.line[..e.length]);
            }
            3 => {
                // Ctrl+C: abandon the line
                e.finish();
                c::console_write(c"^C\n".as_ptr());
                out[0] = 0;
                return 0;
            }
            8 => {
                if e.cursor > 0 {
                    e.cursor -= 1;
                    e.delete_at(e.cursor);
                }
            }
            KEY_DELETE => {
                if e.cursor < e.length {
                    e.delete_at(e.cursor);
                }
            }
            KEY_LEFT => {
                if e.cursor > 0 {
                    e.cursor -= 1;
                    e.place_cursor();
                }
            }
            KEY_RIGHT => {
                // at the end: take the AI's guess
                if e.cursor < e.length {
                    e.cursor += 1;
                    e.place_cursor();
                } else if e.hint_length != 0 {
                    let taken = e.hint;
                    e.insert(&taken[..e.hint_length]);
                }
            }
            KEY_HOME | 1 => {
                e.cursor = 0;
                e.place_cursor();
            }
            KEY_END | 5 => {
                e.cursor = e.length;
                e.place_cursor();
            }
            KEY_UP | KEY_DOWN => {
                let size = history_size();
                if browse == size {
                    draft_length = copy_c(&mut draft, &e.line[..e.length]);
                }
                if key == KEY_UP && browse > 0 {
                    browse -= 1;
                } else if key == KEY_DOWN && browse < size {
                    browse += 1;
                } else {
                    seen = c::console_output_count();
                    continue;
                }
                if browse == size {
                    e.replace(&draft[..draft_length]);
                } else {
                    let mut entry = [0u8; LINE_MAX];
                    let n = copy_c(&mut entry, cstr(history_get(browse)));
                    e.replace(&entry[..n]);
                }
            }
            9 => complete(&mut e),
            21 => e.replace(b""), // Ctrl+U: erase the line
            12 => {
                // Ctrl+L: clear the screen, keep the line
                c::console_clear();
                e.reprint();
            }
            32..=126 => e.insert(&[key as u8]),
            _ => {}
        }
        seen = c::console_output_count();
    }
}

// ---- parsing: quotes, pipes and redirection -----------------------------------

struct Stage {
    argc: usize,
    argv: [*mut c_char; ARG_MAX],
    command: Option<&'static Command>, // a built-in, or None for a program
}

struct Parsed {
    stages: [Stage; MAX_STAGES], // a | b | c
    count: usize,
    input: *mut c_char,    // file after <
    redirect: *mut c_char, // file after > or >>
    append: bool,
    background: bool, // ends with &
}

#[derive(PartialEq)]
enum Expect {
    Nothing,
    Input,
    Redirect,
}

/// Splits `line` into commands joined by | and their words, in `storage`.
/// Double quotes group words, a backslash escapes the next character,
/// < file feeds the first command, > or >> file takes the last one's
/// output, and a final & runs the line in the background.
fn parse(line: &[u8], storage: &mut [u8; EXPANDED_MAX * 2], p: &mut Parsed) -> Result<(), &'static CStr> {
    let at = |i: usize| line.get(i).copied().unwrap_or(0);
    let mut c = 0;
    let mut out = 0;
    let mut expect = Expect::Nothing;
    loop {
        while at(c) == b' ' {
            c += 1;
        }
        let ch = at(c);
        if ch == 0 {
            break;
        }
        let s = p.count - 1;
        if p.background {
            return Err(c"& must come at the end");
        }
        if expect != Expect::Nothing && matches!(ch, b'&' | b'|' | b'<' | b'>') {
            return Err(c"missing file name after < or >");
        }
        match ch {
            b'&' => {
                p.background = true;
                c += 1;
            }
            b'|' => {
                if p.stages[s].argc == 0 {
                    return Err(c"missing command before |");
                }
                if !p.redirect.is_null() {
                    return Err(c"> goes after the last command");
                }
                if p.count == MAX_STAGES {
                    return Err(c"too many | (at most 6 commands)");
                }
                p.count += 1;
                c += 1;
            }
            b'<' => {
                if p.count > 1 {
                    return Err(c"< goes with the first command");
                }
                if !p.input.is_null() {
                    return Err(c"only one < is allowed");
                }
                expect = Expect::Input;
                c += 1;
            }
            b'>' => {
                if !p.redirect.is_null() {
                    return Err(c"only one > or >> is allowed");
                }
                p.append = at(c + 1) == b'>';
                c += if p.append { 2 } else { 1 };
                expect = Expect::Redirect;
            }
            _ => {
                let word = out;
                let mut quoted = false;
                while at(c) != 0 && (quoted || !b" <>&|".contains(&at(c))) {
                    if at(c) == b'"' {
                        quoted = !quoted;
                    } else if at(c) == b'\\' && at(c + 1) != 0 {
                        c += 1;
                        storage[out] = at(c);
                        out += 1;
                    } else {
                        storage[out] = at(c);
                        out += 1;
                    }
                    c += 1;
                }
                if quoted {
                    return Err(c"missing closing quote");
                }
                storage[out] = 0;
                out += 1;
                let word = unsafe { storage.as_mut_ptr().add(word) } as *mut c_char;
                match expect {
                    Expect::Input => p.input = word,
                    Expect::Redirect => p.redirect = word,
                    Expect::Nothing => {
                        let stage = &mut p.stages[s];
                        if stage.argc == ARG_MAX {
                            return Err(c"too many arguments");
                        }
                        stage.argv[stage.argc] = word;
                        stage.argc += 1;
                    }
                }
                expect = Expect::Nothing;
            }
        }
    }
    if expect != Expect::Nothing {
        return Err(c"missing file name after < or >");
    }
    if p.count > 1 && p.stages[p.count - 1].argc == 0 {
        return Err(c"missing command after |");
    }
    Ok(())
}

// ---- output capture for built-ins in pipes and > --------------------------------

struct Capture {
    data: *mut u8,
    length: u32,
    capacity: u32,
    failed: bool,
}

impl Capture {
    const EMPTY: Capture = Capture { data: null_mut(), length: 0, capacity: 0, failed: false };

    unsafe fn push(&mut self, c: u8) {
        if self.failed {
            return;
        }
        if self.length == self.capacity {
            let capacity = if self.capacity != 0 { self.capacity * 2 } else { 256 };
            let grown = c::kmalloc(capacity as usize) as *mut u8;
            if grown.is_null() {
                self.failed = true;
                return;
            }
            if self.length != 0 {
                core::ptr::copy_nonoverlapping(self.data, grown, self.length as usize);
            }
            c::kfree(self.data as *mut c_void);
            self.data = grown;
            self.capacity = capacity;
        }
        *self.data.add(self.length as usize) = c;
        self.length += 1;
    }

    unsafe fn free(&mut self) {
        c::kfree(self.data as *mut c_void);
        *self = Capture::EMPTY;
    }
}

unsafe extern "C" fn capture_char(c: c_char, context: *mut c_void) {
    (*(context as *mut Capture)).push(c as u8);
}

unsafe fn save_output(name: *const c_char, append: bool, capture: &Capture) {
    let mut file = fs::fs_lookup(cwd(), name);
    let mut result = FS_OK;
    if file.is_null() {
        result = fs::fs_create(cwd(), name, 0, &mut file);
    }
    if result == FS_OK {
        result = if (*file).is_dir != 0 {
            FS_IS_DIR
        } else {
            fs::fs_write(file, capture.data as *const c_char, capture.length, append as i32)
        };
    }
    if capture.failed {
        result = FS_NO_MEMORY;
    }
    if result != FS_OK {
        kprintf(c"%s: %s\n".as_ptr(), name, fs::fs_error(result));
    }
}

// ---- running command lines ------------------------------------------------------

unsafe fn start_error(code: i32, name: *const c_char, redirect: *const c_char) {
    match code {
        c::PROCESS_BAD_FILE => kprintf(c"%s: not a Yiadom program (expected a 32-bit ELF executable)\n".as_ptr(), name),
        c::PROCESS_NO_MEMORY => kprintf(c"%s: not enough memory to start\n".as_ptr(), name),
        c::PROCESS_TOO_MANY => kprintf(c"%s: too many programs running (see 'jobs')\n".as_ptr(), name),
        c::PROCESS_BAD_OUTPUT => kprintf(c"%s: cannot write to that file\n".as_ptr(), redirect),
        _ => kprintf(c"%s: command not found (type 'help')\n".as_ptr(), name),
    }
}

/// The shell's own ends of the pipes: it feeds programs from built-ins and
/// collects their output for built-ins. pipes[i] joins stage i to i+1.
struct Ends {
    pipes: [*mut Pipe; MAX_STAGES],
    reading: [bool; MAX_STAGES],
    writing: [bool; MAX_STAGES],
}

impl Ends {
    unsafe fn let_go(&mut self, i: usize, writer: bool) {
        let held = if writer { &mut self.writing[i] } else { &mut self.reading[i] };
        if *held {
            *held = false;
            crate::pipe::pipe_close(self.pipes[i], writer as i32);
        }
    }

    unsafe fn let_go_all(&mut self) {
        for i in 0..MAX_STAGES {
            self.let_go(i, false);
            self.let_go(i, true);
        }
    }
}

/// Reads a pipe to its end.
unsafe fn drain(pipe: *mut Pipe, capture: &mut Capture) {
    let mut chunk = [0u8; 128];
    loop {
        let n = crate::pipe::pipe_read(pipe, chunk.as_mut_ptr(), chunk.len() as u32);
        if n <= 0 {
            break;
        }
        for &b in &chunk[..n as usize] {
            capture.push(b);
        }
    }
    if crate::pipe::pipe_failed(pipe) != 0 {
        capture.failed = true;
    }
}

/// Runs a parsed line; returns its status: the last program's exit code,
/// or the built-in's.
unsafe fn run_parsed(p: &mut Parsed, input: *const Node) -> i32 {
    use crate::pipe::{pipe_close, pipe_from, pipe_new, pipe_open, pipe_write};
    let last = p.count - 1;
    let programs = p.stages[..p.count].iter().filter(|s| s.command.is_none()).count();
    let group = if programs != 0 { c::process_group_new() } else { 0 };

    // Pipes wherever a program is on either side. The shell holds both
    // ends of each while the programs are added, so none closes early.
    let mut e = Ends { pipes: [null_mut(); MAX_STAGES], reading: [false; MAX_STAGES], writing: [false; MAX_STAGES] };
    let mut first: *mut Pipe = null_mut(); // < file for a program
    let mut ok = true;
    for i in 0..last {
        if !ok {
            break;
        }
        if p.stages[i].command.is_some() && p.stages[i + 1].command.is_some() {
            continue;
        }
        // A pipe into the shell must never fill: the shell reads it last.
        e.pipes[i] = pipe_new(if p.stages[i + 1].command.is_some() { 0 } else { c::PIPE_SIZE });
        ok = !e.pipes[i].is_null();
        if ok {
            pipe_open(e.pipes[i], 0);
            pipe_open(e.pipes[i], 1);
            e.reading[i] = true;
            e.writing[i] = true;
        }
    }
    if ok && !input.is_null() && p.stages[0].command.is_none() {
        first = pipe_from((*input).data, (*input).size);
        ok = !first.is_null();
        if ok {
            pipe_open(first, 0);
        }
    }
    if !ok {
        kprintf(c"not enough memory for the pipes\n".as_ptr());
    }

    for i in 0..p.count {
        if !ok {
            break;
        }
        if p.stages[i].command.is_some() {
            continue;
        }
        let from = if i > 0 { e.pipes[i - 1] } else { first };
        let to = if i < last { e.pipes[i] } else { null_mut() };
        let redirect = if i == last { p.redirect } else { null_mut() };
        let s = &mut p.stages[i];
        let code = c::process_add(group, cwd(), s.argc as i32, s.argv.as_mut_ptr(), from, to, redirect, p.append as i32);
        if code != 0 {
            start_error(code, s.argv[0], p.redirect);
            ok = false;
        }
    }
    if !ok {
        if group != 0 {
            c::process_group_cancel(group);
        }
        e.let_go_all();
        pipe_close(first, 0);
        return 126;
    }

    // Keep only the ends a built-in uses: reading what a program sends
    // it, writing what it sends a program.
    pipe_close(first, 0);
    for i in 0..last {
        if p.stages[i + 1].command.is_none() {
            e.let_go(i, false);
        }
        if p.stages[i].command.is_none() {
            e.let_go(i, true);
        }
    }
    if group != 0 {
        c::process_group_start(group, p.background as i32);
    }
    if p.background {
        return 0;
    }

    let mut status = 0;
    let mut input_text = Capture::EMPTY;
    let mut output = Capture::EMPTY;
    let interrupted = || group != 0 && c::process_group_interrupted(group) != 0;
    for i in 0..p.count {
        let Some(command) = p.stages[i].command else { continue };
        if interrupted() {
            break;
        }
        // Its input: the < file, a program's output, or the built-in before.
        input_text.free();
        if i > 0 && p.stages[i - 1].command.is_none() {
            drain(e.pipes[i - 1], &mut input_text);
            e.let_go(i - 1, false);
            if interrupted() {
                break;
            }
        } else if i > 0 {
            input_text = core::mem::replace(&mut output, Capture::EMPTY);
        }

        set_status(0);
        let args: Args = &p.stages[i].argv[..p.stages[i].argc];
        if i == last && p.redirect.is_null() {
            (command.run)(args);
        } else {
            // Capture it, and the programs it starts (sh); put back any
            // capture this line itself runs inside.
            let mut outer: CaptureFn = None;
            let mut outer_context: *mut c_void = null_mut();
            c::console_capture_get(&mut outer, &mut outer_context);
            let from = c::process_capture_from(c::process_next_group());
            c::console_capture(Some(capture_char), &mut output as *mut Capture as *mut c_void);
            (command.run)(args);
            c::console_capture(outer, outer_context);
            c::process_capture_from(from);
        }
        status = state().builtin_status;
        if i == last && !p.redirect.is_null() {
            save_output(p.redirect, p.append, &output);
        }
        if i < last && p.stages[i + 1].command.is_none() {
            pipe_write(e.pipes[i], output.data, output.length);
            e.let_go(i, true);
            output.free();
        }
    }
    input_text.free();
    output.free();
    e.let_go_all(); // after Ctrl+C: the ends nobody got to
    if group != 0 {
        let code = c::process_group_wait(group);
        if p.stages[last].command.is_none() {
            status = code;
        }
    }
    status
}

// ---- variables ------------------------------------------------------------------

fn name_char(c: u8, first: bool) -> bool {
    c == b'_' || c.is_ascii_alphabetic() || (!first && c.is_ascii_digit())
}

fn find_var(vars: &[Var], name: &[u8]) -> Option<usize> {
    vars.iter().position(|v| v.name[0] != 0 && until_nul(&v.name) == name)
}

/// Replaces $name, $0..$9 and $? in `text`. None if the result doesn't fit.
unsafe fn expand(text: &[u8], out: &mut [u8; EXPANDED_MAX]) -> Option<usize> {
    let mut n = 0;
    let mut number = [0u8; 12];
    let mut c = 0;
    let at = |i: usize| text.get(i).copied().unwrap_or(0);
    while c < text.len() {
        let value: &[u8];
        if at(c) == b'\\' && at(c + 1) != 0 {
            // keep escapes for the parser: \$ stays
            if n + 2 >= out.len() {
                return None;
            }
            out[n] = at(c);
            out[n + 1] = at(c + 1);
            n += 2;
            c += 2;
            continue;
        }
        if at(c) == b'$' && at(c + 1) == b'?' {
            c::ksnprintf(number.as_mut_ptr() as *mut c_char, number.len(), c"%d".as_ptr(), state().last_status);
            value = until_nul(&number);
            c += 2;
        } else if at(c) == b'$' && at(c + 1).is_ascii_digit() {
            let i = (at(c + 1) - b'0') as usize;
            let s = state();
            value = if i < s.script_argc { cstr(*s.script_argv.add(i)) } else { b"" };
            c += 2;
        } else if at(c) == b'$' && name_char(at(c + 1), true) {
            c += 1;
            let start = c;
            while name_char(at(c), false) {
                c += 1;
            }
            let vars = &state().vars;
            value = match find_var(vars, &text[start..c]) {
                Some(i) => until_nul(&vars[i].value),
                None => b"",
            };
        } else {
            if n + 1 >= out.len() {
                return None;
            }
            out[n] = at(c);
            n += 1;
            c += 1;
            continue;
        }
        if n + value.len() >= out.len() {
            return None;
        }
        out[n..n + value.len()].copy_from_slice(value);
        n += value.len();
    }
    out[n] = 0;
    Some(n)
}

pub unsafe fn cmd_set(args: Args) {
    let s = state();
    if args.len() < 2 {
        for v in s.vars.iter().filter(|v| v.name[0] != 0) {
            kprintf(c"%s=%s\n".as_ptr(), ptr(&v.name), ptr(&v.value));
        }
        return;
    }
    let name = cstr(args[1]);
    let valid = name.len() < VAR_NAME
        && name.first().is_some_and(|&c| name_char(c, true))
        && name[1..].iter().all(|&c| name_char(c, false));
    if !valid {
        kprintf(c"set: %s: names are letters, digits and _ (up to 15)\n".as_ptr(), args[1]);
        s.builtin_status = 1;
        return;
    }
    let mut slot = find_var(&s.vars, name);
    if args.len() == 2 {
        // set name: forget it
        if let Some(i) = slot {
            s.vars[i].name[0] = 0;
        }
        return;
    }
    if slot.is_none() {
        slot = s.vars.iter().position(|v| v.name[0] == 0);
    }
    let Some(slot) = slot else {
        kprintf(c"set: no room for more variables (at most %d)\n".as_ptr(), MAX_VARS as i32);
        s.builtin_status = 1;
        return;
    };
    let var = &mut s.vars[slot];
    copy_c(&mut var.name, name);
    let mut n = 0;
    for (i, &word) in args[2..].iter().enumerate() {
        if i > 0 {
            n += copy_c(&mut var.value[n..], b" ");
        }
        n += copy_c(&mut var.value[n..], cstr(word));
    }
}

// ---- running a line -------------------------------------------------------------

unsafe fn run_line(raw: &[u8]) -> i32 {
    let mut line = [0u8; EXPANDED_MAX];
    let mut storage = [0u8; EXPANDED_MAX * 2]; // not static: scripts run lines inside lines
    let Some(length) = expand(raw, &mut line) else {
        kprintf(c"line too long after replacing $ variables\n".as_ptr());
        return 2;
    };
    const STAGE: Stage = Stage { argc: 0, argv: [null_mut(); ARG_MAX], command: None };
    let mut p = Parsed { stages: [STAGE; MAX_STAGES], count: 1, input: null_mut(), redirect: null_mut(), append: false, background: false };
    if let Err(error) = parse(&line[..length], &mut storage, &mut p) {
        kprintf(c"%s\n".as_ptr(), error.as_ptr());
        return 2;
    }
    if p.stages[0].argc == 0 {
        if !p.input.is_null() || !p.redirect.is_null() || p.background {
            kprintf(c"missing command\n".as_ptr());
            return 2;
        }
        return state().last_status;
    }

    let mut builtins = 0;
    for s in p.stages[..p.count].iter_mut() {
        s.command = commands::find(cstr(s.argv[0]));
        if s.command.is_none() && c::process_find(cwd(), s.argv[0]).is_null() {
            kprintf(c"%s: command not found (type 'help')\n".as_ptr(), s.argv[0]);
            return 127;
        }
        builtins += s.command.is_some() as usize;
    }
    if p.background && builtins != 0 {
        if p.count == 1 {
            kprintf(c"%s: only programs can run in the background\n".as_ptr(), p.stages[0].argv[0]);
        } else {
            kprintf(c"built-in commands can't be part of a background line\n".as_ptr());
        }
        return 2;
    }
    let mut input: *const Node = null();
    if !p.input.is_null() {
        input = fs::fs_lookup(cwd(), p.input);
        if input.is_null() || (*input).is_dir != 0 {
            kprintf(c"%s: %s\n".as_ptr(), p.input, fs::fs_error(if input.is_null() { FS_NOT_FOUND } else { FS_IS_DIR }));
            return 1;
        }
    }
    run_parsed(&mut p, input)
}

// ---- scripts ----------------------------------------------------------------------

pub unsafe fn cmd_exit(args: Args) {
    let s = state();
    if s.script_depth == 0 {
        if c::desktop_active() != 0 {
            c::console_close_own(); // closes this terminal
            return;
        }
        kprintf(c"exit: only works in a script or a desktop terminal (shutdown powers off)\n".as_ptr());
        s.builtin_status = 1;
        return;
    }
    s.script_exit = true;
    s.builtin_status = match args.get(1) {
        None => s.last_status,
        Some(&word) => {
            let text = cstr(word);
            let negative = text.first() == Some(&b'-');
            let digits = &text[negative as usize..];
            let code = digits.iter().take_while(|c| c.is_ascii_digit()).fold(0i32, |n, &d| n.wrapping_mul(10).wrapping_add((d - b'0') as i32));
            if negative { -code } else { code }
        }
    };
}

/// sh file [args]: runs each line of a file as if typed. # starts a
/// comment line; $1..$9 are the arguments; it stops at exit or Ctrl+C.
pub unsafe fn cmd_sh(args: Args) {
    if args.len() < 2 {
        kprintf(c"usage: sh file [arguments...]\n".as_ptr());
        return set_status(2);
    }
    if state().script_depth == MAX_DEPTH {
        kprintf(c"sh: scripts nested more than %d deep\n".as_ptr(), MAX_DEPTH);
        return set_status(2);
    }
    let file = fs::fs_lookup(cwd(), args[1]);
    if file.is_null() || (*file).is_dir != 0 {
        kprintf(c"sh: %s: %s\n".as_ptr(), args[1], fs::fs_error(if file.is_null() { FS_NOT_FOUND } else { FS_IS_DIR }));
        return set_status(1);
    }
    // A copy: the script may change its own file while it runs.
    let size = (*file).size as usize;
    let copy = c::kmalloc(size + 1) as *mut u8;
    if copy.is_null() {
        kprintf(c"sh: not enough memory\n".as_ptr());
        return set_status(1);
    }
    if size != 0 {
        core::ptr::copy_nonoverlapping((*file).data, copy, size);
    }
    let text = core::slice::from_raw_parts(copy, size);

    let (saved_argc, saved_argv) = {
        let s = state();
        let saved = (s.script_argc, s.script_argv);
        s.script_argc = args.len() - 1;
        s.script_argv = args[1..].as_ptr();
        s.script_depth += 1;
        saved
    };
    let mut status = 0;
    let mut number = 0u32;
    // Lines end at \n or a NUL, as in C.
    let text = until_nul(text);
    for raw in text.split(|&b| b == b'\n') {
        if state().script_exit {
            break;
        }
        number += 1;
        let line = raw.strip_suffix(b"\r").unwrap_or(raw);
        let start = line.iter().position(|&b| b != b' ' && b != b'\t').unwrap_or(line.len());
        let line = &line[start..];
        if line.is_empty() || line[0] == b'#' {
            continue;
        }
        if line.len() >= LINE_MAX {
            kprintf(c"sh: %s line %u is too long\n".as_ptr(), args[1], number);
            continue;
        }
        status = run_line(line);
        state().last_status = status;
        c::process_report();
        if status == 130 {
            kprintf(c"sh: %s stopped\n".as_ptr(), args[1]);
            break;
        }
    }
    let s = state();
    if s.script_exit {
        status = s.builtin_status;
        s.script_exit = false;
    }
    s.script_depth -= 1;
    s.script_argc = saved_argc;
    s.script_argv = saved_argv;
    c::kfree(copy as *mut c_void);
    s.builtin_status = status;
}

#[no_mangle]
pub unsafe extern "C" fn shell_run(first: i32) {
    let s = c::kmalloc(core::mem::size_of::<State>()) as *mut State;
    if s.is_null() {
        kprintf(c"shell: out of memory\n".as_ptr());
        return;
    }
    core::ptr::write_bytes(s as *mut u8, 0, core::mem::size_of::<State>());
    c::console_set_shell(s as *mut c_void);
    let mut home = fs::fs_lookup(null_mut(), c"/home".as_ptr());
    if home.is_null() {
        home = fs::fs_root();
    }
    set_cwd(home);
    fs::fs_keep(null_mut(), home);
    if first != 0 {
        commands::commands_print_banner();
    }
    if !fs::fs_lookup(null_mut(), c"/etc/startup".as_ptr()).is_null() {
        let mut startup = [c"sh".as_ptr() as *mut c_char, c"/etc/startup".as_ptr() as *mut c_char];
        cmd_sh(&mut startup[..]);
    }
    let command = c::console_take_start_command();
    if !command.is_null() {
        // a program asked for this terminal to run something
        kprintf(c"%s\n".as_ptr(), command);
        history_add(cstr(command));
        let status = run_line(cstr(command));
        state().last_status = status;
        c::kfree(command as *mut c_void);
    }

    let mut line = [0u8; LINE_MAX];
    while c::console_closing() == 0 {
        c::process_report();
        let length = read_line(&mut line);
        if length != 0 && c::console_closing() == 0 {
            history_add(&line[..length]);
            crate::ai::ai_learn_command(ptr(&line));
            let status = run_line(&line[..length]);
            state().last_status = status;
        }
    }
    fs::fs_keep(cwd(), null_mut());
    c::console_set_shell(null_mut());
    c::kfree(s as *mut c_void);
}
