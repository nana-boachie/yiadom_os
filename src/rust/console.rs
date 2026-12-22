//! Terminals: grids of character cells with a cursor, each with its own
//! keyboard queue and shell (console.h describes the interface).
//!
//! Text mode has one terminal, drawn straight into VGA memory; the desktop
//! has several, painted into tiles by desktop.rs. Every task writes to and
//! reads from the terminal it was started in. keyboard.c and process.c use
//! the struct's fields directly, so `Terminal` keeps exactly the layout of
//! C's `struct terminal`; console.h checks the size and a few offsets.
use crate::c::{self, CaptureFn, NoInterrupts, Task, TaskFields};
use core::ffi::{c_char, c_void};
use core::mem::{offset_of, size_of};
use core::ptr::{self, addr_of_mut, null_mut};

pub const TERMINAL_KEYS: u32 = 128;
pub const WINDOW_EVENTS: u32 = 32;
const STATUS_COLOR: u8 = 0x1F;
const VGA: *mut u16 = 0xB8000 as *mut u16;
const VGA_WIDTH: u32 = 80;

/// Filled in when a task ends, for whoever started it (C's struct task_wait).
#[repr(C)]
pub struct TaskWait {
    pub done: i32, // volatile: read and written with interrupts off, or by ptr::read_volatile
    pub code: i32,
}

/// Something that happened to a program's window (C's struct window_event).
#[repr(C)]
#[derive(Clone, Copy)]
pub struct WindowEvent {
    pub kind: u16,
    pub key: u16,
    pub x: i16, // mouse position in the window; its size for a redraw
    pub y: i16,
    pub buttons: u32,
}

pub const EVENT_REDRAW: u16 = 1;
pub const EVENT_KEY: u16 = 2;
pub const EVENT_MOUSE_DOWN: u16 = 3;
pub const EVENT_MOUSE_UP: u16 = 4;
pub const EVENT_MOUSE_MOVE: u16 = 5;
pub const EVENT_CLOSE: u16 = 6;
pub const NO_EVENT: WindowEvent = WindowEvent { kind: 0, key: 0, x: 0, y: 0, buttons: 0 };

#[repr(C)]
pub struct Terminal {
    pub cells: *mut u16, // rows x columns of character | attribute << 8
    pub columns: u32,
    pub rows: u32,
    pub top: u32, // the console uses rows top..rows-1
    pub row: u32, // the cursor
    pub column: u32,
    pub color: u8,
    pub hardware_cursor: u8,
    pub closing: u8,
    pub number: u8,
    pub output_count: u32, // characters written: the line editor's check
    pub scrolled: u32,     // lines scrolled since the desktop last drew it
    pub capture: CaptureFn, // "command > file": output goes here instead
    pub capture_context: *mut c_void,
    pub capture_owner: *mut Task,
    pub keys: [u8; TERMINAL_KEYS as usize], // typed keys waiting to be read
    pub head: u32,
    pub tail: u32,
    pub waiter: *mut Task, // blocked in keyboard_getkey
    pub foreground: u32,   // process.c: the group that gets the keys
    pub interrupted: u32,  // the last group stopped with Ctrl+C
    pub capture_from: u32,
    pub shell_task: *mut Task,
    pub shell: *mut c_void, // shell.rs's state for this terminal
    pub shell_ended: TaskWait,
    pub start_command: *mut c_char, // run by a new shell before its first prompt
    // desktop.rs
    pub x: i32, // the tile, in pixels
    pub y: i32,
    pub width: i32,
    pub height: i32,
    pub shown: *mut u16,   // what is on the screen now
    pub drawn_cursor: i32, // cell with the cursor drawn, -1 none
    pub repaint: u8,
    // program windows
    pub is_window: u8,
    pub redraw: u8,
    pub close_asked: u8,
    pub close_sent: u8,
    pub close_deadline: u32, // timer tick: stop the program if it is still open
    pub owner: *mut Task,
    pub events: [WindowEvent; WINDOW_EVENTS as usize],
    pub event_head: u32,
    pub event_tail: u32,
}

// The same numbers are checked in console.h, against the C struct.
const _: () = assert!(size_of::<Terminal>() == 652);
const _: () = assert!(offset_of!(Terminal, keys) == 48);
const _: () = assert!(offset_of!(Terminal, shell_ended) == 208);
const _: () = assert!(offset_of!(Terminal, close_deadline) == 252);
const _: () = assert!(offset_of!(Terminal, event_tail) == 648);

static mut TEXT: Terminal = Terminal {
    cells: VGA, columns: VGA_WIDTH, rows: 25, top: 1, row: 1, column: 0,
    color: 0x07, hardware_cursor: 1, closing: 0, number: 0, output_count: 0, scrolled: 0,
    capture: None, capture_context: null_mut(), capture_owner: null_mut(),
    keys: [0; TERMINAL_KEYS as usize], head: 0, tail: 0, waiter: null_mut(),
    foreground: 0, interrupted: 0, capture_from: u32::MAX, shell_task: null_mut(), shell: null_mut(),
    shell_ended: TaskWait { done: 0, code: 0 }, start_command: null_mut(),
    x: 0, y: 0, width: 0, height: 0, shown: null_mut(), drawn_cursor: -1, repaint: 0,
    is_window: 0, redraw: 0, close_asked: 0, close_sent: 0, close_deadline: 0, owner: null_mut(),
    events: [NO_EVENT; WINDOW_EVENTS as usize], event_head: 0, event_tail: 0,
};
static mut FOCUSED: *mut Terminal = addr_of_mut!(TEXT);
static mut LAST_TEXT: *mut Terminal = null_mut(); // the focused terminal, when a window has the focus
static mut STATUS_CELLS: *mut u16 = VGA; // VGA row 0 until the desktop starts
static mut STATUS_WIDTH: u32 = VGA_WIDTH;

fn cell(character: u8, attribute: u8) -> u16 {
    character as u16 | (attribute as u16) << 8
}

unsafe fn blank(cells: *mut u16, count: u32, color: u8) {
    for i in 0..count as usize {
        *cells.add(i) = cell(b' ', color);
    }
}

unsafe fn update_cursor(t: &Terminal) {
    if t.hardware_cursor == 0 {
        return; // the desktop draws its own
    }
    let position = (t.row * t.columns + t.column) as u16;
    c::outb(0x3D4, 0x0F);
    c::outb(0x3D5, position as u8);
    c::outb(0x3D4, 0x0E);
    c::outb(0x3D5, (position >> 8) as u8);
}

/// The caller's terminal.
unsafe fn mine<'a>() -> &'a mut Terminal {
    &mut *console_terminal()
}

#[no_mangle]
pub unsafe extern "C" fn console_text_terminal() -> *mut Terminal {
    addr_of_mut!(TEXT)
}

#[no_mangle]
pub unsafe extern "C" fn console_new_terminal(columns: u32, rows: u32) -> *mut Terminal {
    let t = c::kzalloc(size_of::<Terminal>()) as *mut Terminal;
    if t.is_null() {
        return t;
    }
    (*t).color = 0x07;
    (*t).capture_from = u32::MAX;
    (*t).drawn_cursor = -1;
    if console_resize(t, columns, rows) == 0 {
        c::kfree(t as *mut c_void);
        return null_mut();
    }
    t
}

#[no_mangle]
pub unsafe extern "C" fn console_free_terminal(t: *mut Terminal) {
    if FOCUSED == t {
        FOCUSED = null_mut();
    }
    if LAST_TEXT == t {
        LAST_TEXT = null_mut();
    }
    c::kfree((*t).cells as *mut c_void);
    c::kfree((*t).shown as *mut c_void);
    c::kfree(t as *mut c_void);
}

#[no_mangle]
pub unsafe extern "C" fn console_resize(t: *mut Terminal, columns: u32, rows: u32) -> i32 {
    let t = &mut *t;
    let columns = columns.min(c::MAX_COLUMNS as u32);
    let count = (columns * rows) as usize;
    let cells = c::kmalloc(count * 2) as *mut u16;
    let shown = c::kmalloc(count * 2) as *mut u16;
    if cells.is_null() || shown.is_null() {
        c::kfree(cells as *mut c_void);
        c::kfree(shown as *mut c_void);
        return 0;
    }
    blank(cells, count as u32, t.color);
    ptr::write_bytes(shown, 0xFF, count); // nothing drawn yet

    let guard = NoInterrupts::new();
    // Keep the rows that end at the cursor, so the prompt stays in view.
    let cursor_row = if t.cells.is_null() { t.top } else { t.row };
    let skip = if cursor_row >= rows { cursor_row + 1 - rows } else { 0 };
    if !t.cells.is_null() {
        let mut r = 0;
        while r + skip < t.rows && r < rows {
            for column in 0..t.columns.min(columns) {
                *cells.add((r * columns + column) as usize) = *t.cells.add(((r + skip) * t.columns + column) as usize);
            }
            r += 1;
        }
    }
    let old_cells = t.cells;
    let old_shown = t.shown;
    t.hardware_cursor = 0;
    t.cells = cells;
    t.shown = shown;
    t.columns = columns;
    t.rows = rows;
    t.row = cursor_row - skip;
    if t.column >= columns {
        t.column = columns - 1;
    }
    t.drawn_cursor = -1;
    t.scrolled = 0;
    t.repaint = 1;
    drop(guard);
    if old_cells != VGA {
        c::kfree(old_cells as *mut c_void);
    }
    c::kfree(old_shown as *mut c_void);
    1
}

#[no_mangle]
pub unsafe extern "C" fn console_terminal_of(task: *const Task) -> *mut Terminal {
    if !task.is_null() {
        let term = (*(task as *const TaskFields)).term;
        if !term.is_null() {
            return term;
        }
    }
    if !FOCUSED.is_null() && (*FOCUSED).is_window == 0 {
        return FOCUSED;
    }
    if LAST_TEXT.is_null() { addr_of_mut!(TEXT) } else { LAST_TEXT } // no terminal open: nowhere visible
}

#[no_mangle]
pub unsafe extern "C" fn console_terminal() -> *mut Terminal {
    console_terminal_of(c::task_current())
}

#[no_mangle]
pub unsafe extern "C" fn console_focused() -> *mut Terminal {
    FOCUSED
}

#[no_mangle]
pub unsafe extern "C" fn console_focus(t: *mut Terminal) {
    FOCUSED = t;
    if !t.is_null() && (*t).is_window == 0 {
        LAST_TEXT = t;
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_shell() -> *mut c_void {
    mine().shell
}

#[no_mangle]
pub unsafe extern "C" fn console_set_shell(state: *mut c_void) {
    let t = mine();
    t.shell = state;
    if !state.is_null() {
        t.shell_task = c::task_current();
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_take_start_command() -> *mut c_char {
    core::mem::replace(&mut mine().start_command, null_mut())
}

#[no_mangle]
pub unsafe extern "C" fn console_close_own() {
    mine().closing = 1;
}

#[no_mangle]
pub unsafe extern "C" fn console_closing() -> i32 {
    mine().closing as i32
}

#[no_mangle]
pub unsafe extern "C" fn console_set_color(color: u8) {
    mine().color = color;
}

#[no_mangle]
pub unsafe extern "C" fn console_get_color() -> u8 {
    mine().color
}

#[no_mangle]
pub unsafe extern "C" fn console_clear() {
    let t = mine();
    let _guard = NoInterrupts::new();
    blank(t.cells.add((t.top * t.columns) as usize), (t.rows - t.top) * t.columns, t.color);
    t.row = t.top;
    t.column = 0;
    update_cursor(t);
}

unsafe fn next_line(t: &mut Terminal) {
    t.column = 0;
    t.row += 1;
    if t.row < t.rows {
        return;
    }
    let first = t.cells.add((t.top * t.columns) as usize);
    ptr::copy(first.add(t.columns as usize), first, ((t.rows - 1 - t.top) * t.columns) as usize);
    t.row = t.rows - 1;
    blank(t.cells.add((t.row * t.columns) as usize), t.columns, t.color);
    t.scrolled += 1;
}

unsafe fn put(t: &mut Terminal, c: u8) {
    t.output_count += 1;
    c::serial_putc(c as c_char);
    match c {
        b'\n' => next_line(t),
        b'\r' => t.column = 0,
        8 => {
            if t.column > 0 {
                t.column -= 1;
                *t.cells.add((t.row * t.columns + t.column) as usize) = cell(b' ', t.color);
            }
        }
        b'\t' => loop {
            put(t, b' ');
            if t.column % 4 == 0 {
                break;
            }
        },
        _ => {
            *t.cells.add((t.row * t.columns + t.column) as usize) = cell(c, t.color);
            t.column += 1;
            if t.column == t.columns {
                next_line(t);
            }
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_write_to(t: *mut Terminal, text: *const c_char) {
    if t.is_null() || (*t).is_window != 0 {
        return; // a program's window has no text
    }
    let t = &mut *t;
    let _guard = NoInterrupts::new();
    for &c in c::cstr(text) {
        put(t, c);
    }
    update_cursor(t);
}

/// The capture function, if the caller is the task that set it.
unsafe fn my_capture(t: &Terminal) -> CaptureFn {
    if t.capture_owner == c::task_current() { t.capture } else { None }
}

#[no_mangle]
pub unsafe extern "C" fn console_putc(c: c_char) {
    let t = mine();
    if let Some(capture) = my_capture(t) {
        return capture(c, t.capture_context);
    }
    let _guard = NoInterrupts::new();
    put(t, c as u8);
    update_cursor(t);
}

#[no_mangle]
pub unsafe extern "C" fn console_write(text: *const c_char) {
    let t = mine();
    if let Some(capture) = my_capture(t) {
        for &c in c::cstr(text) {
            capture(c as c_char, t.capture_context);
        }
        return;
    }
    console_write_to(t, text);
}

#[no_mangle]
pub unsafe extern "C" fn console_status(text: *const c_char) {
    let _guard = NoInterrupts::new();
    let mut text = c::cstr(text).iter();
    for i in 0..STATUS_WIDTH as usize {
        *STATUS_CELLS.add(i) = cell(*text.next().unwrap_or(&b' '), STATUS_COLOR);
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_status_to(cells: *mut u16, width: u32) {
    STATUS_CELLS = cells;
    STATUS_WIDTH = width;
}

#[no_mangle]
pub unsafe extern "C" fn console_size(columns: *mut u32, rows: *mut u32) {
    let t = mine();
    *columns = t.columns;
    *rows = t.rows - t.top;
}

#[no_mangle]
pub unsafe extern "C" fn console_column() -> u32 {
    mine().column
}

#[no_mangle]
pub unsafe extern "C" fn console_set_column(column: u32) {
    let t = mine();
    let _guard = NoInterrupts::new();
    t.column = column.min(t.columns - 1);
    update_cursor(t);
}

#[no_mangle]
pub unsafe extern "C" fn console_capture_get(function: *mut CaptureFn, context: *mut *mut c_void) {
    let t = mine();
    *function = t.capture;
    *context = t.capture_context;
}

#[no_mangle]
pub unsafe extern "C" fn console_capturing() -> i32 {
    mine().capture.is_some() as i32
}

#[no_mangle]
pub unsafe extern "C" fn console_capture_putc(c: c_char) -> i32 {
    let t = mine();
    match t.capture {
        Some(function) => {
            function(c, t.capture_context);
            1
        }
        None => 0,
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_capture(function: CaptureFn, context: *mut c_void) {
    let t = mine();
    let _guard = NoInterrupts::new();
    t.capture = function;
    t.capture_context = context;
    t.capture_owner = c::task_current();
}

/// Writes text into the cursor's row from column `start`, in one colour.
unsafe fn draw_row(t: &mut Terminal, start: u32, text: *const c_char, attribute: u8) {
    let row = t.cells.add((t.row * t.columns) as usize);
    for (at, &c) in (start..t.columns).zip(c::cstr(text)) {
        *row.add(at as usize) = cell(c, attribute);
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_draw(start: u32, text: *const c_char, cursor: u32) {
    let t = mine();
    let _guard = NoInterrupts::new();
    draw_row(t, start, text, t.color);
    t.column = cursor.min(t.columns - 1);
    update_cursor(t);
}

#[no_mangle]
pub unsafe extern "C" fn console_draw_color(start: u32, text: *const c_char, attribute: u8) {
    let t = mine();
    let _guard = NoInterrupts::new();
    draw_row(t, start, text, attribute);
}

#[no_mangle]
pub unsafe extern "C" fn console_output_count() -> u32 {
    mine().output_count
}

#[no_mangle]
pub unsafe extern "C" fn console_put(row: u32, column: u32, text: *const c_char, attribute: u8) {
    let t = mine();
    let row = row + t.top;
    if row >= t.rows {
        return;
    }
    let _guard = NoInterrupts::new();
    let line = t.cells.add((row * t.columns) as usize);
    for (at, &c) in (column..t.columns).zip(c::cstr(text)) {
        *line.add(at as usize) = cell(c, attribute);
    }
}

#[no_mangle]
pub unsafe extern "C" fn console_put_cells(row: u32, column: u32, cells: *const u16, count: u32) {
    let t = mine();
    let row = row + t.top;
    if row >= t.rows || column >= t.columns {
        return;
    }
    let count = count.min(t.columns - column);
    let _guard = NoInterrupts::new();
    ptr::copy_nonoverlapping(cells, t.cells.add((row * t.columns + column) as usize), count as usize);
}

#[no_mangle]
pub unsafe extern "C" fn console_place_cursor(row: u32, column: u32) {
    let t = mine();
    let _guard = NoInterrupts::new();
    t.row = (row + t.top).min(t.rows - 1);
    t.column = column.min(t.columns - 1);
    update_cursor(t);
}

#[no_mangle]
pub unsafe extern "C" fn console_cell_at(x: i32, y: i32, row: *mut u32, column: *mut u32) -> i32 {
    let t = mine();
    let (mut x, mut y) = (x, y);
    if !crate::desktop::is_active() {
        // text mode: 8 x 16 pixel cells from the top left
        x /= 8;
        y = y / 16 - t.top as i32;
    } else if crate::desktop::desktop_cell_at(t, &mut x, &mut y) == 0 {
        return 0;
    }
    if x < 0 || y < 0 || x >= t.columns as i32 || y >= (t.rows - t.top) as i32 {
        return 0;
    }
    *row = y as u32;
    *column = x as u32;
    1
}
