//! The desktop (desktop.h): terminals and program windows tiled on a
//! 1024 x 768 screen, the first one on the left and the rest stacked on the
//! right, with a status bar on top. Alt+Enter opens a terminal, Alt+Q closes
//! one, Alt+Tab, Alt+arrows, Alt+1..8 or a click move the focus, Alt+M makes
//! the focused tile the main one, Alt+F shows it full screen, Alt+H lists
//! the keys. The boot task runs desktop_run, which draws everything.
use crate::c::{self, MouseState, NoInterrupts, Task, TaskFields, TaskHead};
use crate::console::*;
use crate::gfx;
use core::ffi::{c_char, c_void};
use core::mem::size_of;
use core::ptr::{self, addr_of_mut, null_mut};

const WIDTH: i32 = 1024;
const HEIGHT: i32 = 768;
const MAX_TERMINALS: usize = 8;
const BAR: i32 = 16;
const GAP: i32 = 4;
const BORDER: i32 = 2;
const INSET: i32 = BORDER + 3;
const POINTER_W: i32 = 11;
const POINTER_H: i32 = 17;
const FRAME_MS: u32 = 20;
const BACKGROUND: u32 = 0x16191E;
const EDGE: u32 = 0x2A2F37;
const FOCUS_EDGE: u32 = 0x6FA8F5;
const COLUMNS: usize = c::MAX_COLUMNS;
const MOUSE_LEFT: u32 = 1;
const KEY_UP: i32 = 0x80;
const KEY_DOWN: i32 = 0x81;
const KEY_LEFT: i32 = 0x82;
const KEY_RIGHT: i32 = 0x83;
const KEY_BACKTAB: i32 = 0x89;
const TASK_DEAD: u32 = 4;

/// The 16 text colors (VGA attribute numbers), a little softer than VGA's.
const PALETTE: [u32; 16] = [
    0x0C0E12, 0x2B4F81, 0x4E9A06, 0x06989A, 0xCC3333, 0x8E5BA8, 0xC4A000, 0xC8CCD0,
    0x5C6370, 0x6FA8F5, 0x8AE234, 0x34E2E2, 0xFF6B6B, 0xD49BE8, 0xFCE94F, 0xF5F7FA,
];

const POINTER: [&[u8]; POINTER_H as usize] = [
    b"X", b"XX", b"X.X", b"X..X", b"X...X", b"X....X", b"X.....X", b"X......X", b"X.......X",
    b"X........X", b"X.....XXXXX", b"X..X..X", b"X.X X..X", b"XX  X..X", b"X    X..X",
    b"     X..X", b"      XX",
];

const HELP: [&[u8]; 18] = [
    b"Yiadom desktop keys",
    b"",
    b"Alt+Shift+Enter  open a terminal (up to 8 tiles);",
    b"                 Alt+Enter too, where QEMU lets it through",
    b"Alt+Q, exit      close the focused tile",
    b"Alt+Tab          next tile; Alt+Shift+Tab goes back",
    b"Alt+arrows       move between tiles",
    b"Alt+1 .. 8       go to tile 1 .. 8 (the numbers up top)",
    b"Alt+M            make this tile the big one on the left",
    b"Alt+F            this tile full screen, and back",
    b"Click            focus a tile, or a number on the top bar",
    b"Ctrl+C           stop the program in this terminal",
    b"Alt+H            show or hide these keys",
    b"",
    b"The first tile fills the left half; the rest stack",
    b"on the right. Type 'help' in a terminal for commands.",
    b"In QEMU: click into the window first so Windows",
    b"doesn't take Alt+Tab; Ctrl+Alt+G frees the mouse.",
];

/// One drawing call from a program (C's struct window_draw).
#[repr(C)]
pub struct WindowDraw {
    pub op: u32,
    pub x: i32, // a rectangle; a line goes from (x, y) to (w, h)
    pub y: i32,
    pub w: i32,
    pub h: i32,
    pub color: u32, // 0xRRGGBB
    pub background: u32,
    pub text: *const u8,
    pub length: u32,
}
const DRAW_FILL: u32 = 1;
const DRAW_LINE: u32 = 2;
const DRAW_TEXT: u32 = 3;

struct Desktop {
    terms: [*mut Terminal; MAX_TERMINALS],
    count: usize,
    focus: usize,
    zoomed: bool,
    active: bool,
    relayout: bool,
    pointer_drawn: bool,
    help_shown: bool, // the Alt+H key list
    help_drawn: bool,
    pointer_x: i32,
    pointer_y: i32,
    under: [u32; (POINTER_W * POINTER_H) as usize],
    bar: [u16; COLUMNS],
    bar_shown: [u16; COLUMNS],
    status_text: [u16; COLUMNS], // the status task writes here
    pending: [*mut Terminal; MAX_TERMINALS], // windows waiting for a tile
    pending_count: usize,
    captured: *mut Terminal, // the window a mouse button was pressed in
    mouse_buttons: u32,
    hotkeys: [u8; 16], // from the keyboard interrupt
    hot_head: usize,
    hot_tail: usize,
    requested: *mut c_char, // a command for a new terminal, from a program
}

static mut D: Desktop = Desktop {
    terms: [null_mut(); MAX_TERMINALS], count: 0, focus: 0, zoomed: false, active: false,
    relayout: false, pointer_drawn: false, help_shown: false, help_drawn: false,
    pointer_x: 0, pointer_y: 0, under: [0; (POINTER_W * POINTER_H) as usize],
    bar: [0; COLUMNS], bar_shown: [0; COLUMNS], status_text: [0; COLUMNS],
    pending: [null_mut(); MAX_TERMINALS], pending_count: 0, captured: null_mut(), mouse_buttons: 0,
    hotkeys: [0; 16], hot_head: 0, hot_tail: 0, requested: null_mut(),
};

extern "C" {
    fn keyboard_wake() -> i32;
    fn keyboard_wake_terminal(t: *mut Terminal) -> i32;
    fn process_terminal_closed(t: *mut Terminal);
    fn task_finish(task: *mut Task, code: i32);
    fn mouse_set_bounds(width: u32, height: u32);
    fn mouse_on_event(callback: extern "C" fn() -> i32);
}

unsafe fn d() -> &'static mut Desktop {
    &mut *addr_of_mut!(D)
}

pub fn is_active() -> bool {
    unsafe { d().active }
}

#[no_mangle]
pub unsafe extern "C" fn desktop_active() -> i32 {
    is_active() as i32
}

/// From the keyboard interrupt, Alt held.
#[no_mangle]
pub unsafe extern "C" fn desktop_hotkey(key: i32) {
    let d = d();
    let next = (d.hot_head + 1) % d.hotkeys.len();
    if key != 0 && next != ptr::read_volatile(&d.hot_tail) {
        d.hotkeys[d.hot_head] = key as u8;
        ptr::write_volatile(&mut d.hot_head, next);
    }
}

/// Turns screen pixels into a cell of t (may fall outside it); 0 if t is hidden.
#[no_mangle]
pub unsafe extern "C" fn desktop_cell_at(t: *const Terminal, x: *mut i32, y: *mut i32) -> i32 {
    if !is_active() || (*t).width <= 0 {
        return 0;
    }
    let dx = *x - ((*t).x + INSET);
    let dy = *y - ((*t).y + INSET);
    *x = if dx < 0 { -1 } else { dx / 8 };
    *y = if dy < 0 { -1 } else { dy / 16 };
    1
}

// ---- layout -----------------------------------------------------------------

unsafe fn place(t: *mut Terminal, x: i32, y: i32, w: i32, h: i32) {
    let t = &mut *t;
    t.x = x;
    t.y = y;
    t.width = w;
    t.height = h;
    t.repaint = 1;
    if w <= 0 || t.is_window != 0 {
        return;
    }
    let columns = ((w - 2 * INSET) / 8) as u32;
    let rows = ((h - 2 * INSET) / 16) as u32;
    if columns != t.columns || rows != t.rows {
        console_resize(t, columns, rows);
    }
}

/// The main tile on the left, the others stacked on the right.
unsafe fn layout(d: &mut Desktop) {
    let top = BAR + GAP;
    let w = WIDTH - 2 * GAP;
    let h = HEIGHT - top - GAP;
    gfx::fill(0, BAR, WIDTH, HEIGHT - BAR, BACKGROUND);
    d.help_drawn = false; // the panel, if shown, is drawn again on top
    for &t in &d.terms[..d.count] {
        place(t, 0, 0, 0, 0);
    }
    if d.count == 0 {
        let hint: &[u8] = b"No terminals open. Press Alt+Shift+Enter for one, or Alt+H for all the keys.";
        gfx::text((WIDTH - hint.len() as i32 * 8) / 2, HEIGHT / 2, hint, PALETTE[8], BACKGROUND);
    } else if d.count == 1 || d.zoomed {
        place(d.terms[if d.zoomed { d.focus } else { 0 }], GAP, top, w, h);
    } else {
        let main_w = (w - GAP) / 2;
        let stack_x = GAP + main_w + GAP;
        let stack_w = w - main_w - GAP;
        place(d.terms[0], GAP, top, main_w, h);
        let n = d.count as i32 - 1;
        let each = (h - (n - 1) * GAP) / n;
        for i in 0..n {
            let y = top + i * (each + GAP);
            place(d.terms[i as usize + 1], stack_x, y, stack_w, if i == n - 1 { top + h - y } else { each });
        }
    }
    d.relayout = false;
}

// ---- drawing ----------------------------------------------------------------

unsafe fn draw_cell(x: i32, y: i32, cell: u16) {
    let attribute = (cell >> 8) as usize;
    gfx::glyph(x, y, cell as u8, PALETTE[attribute & 15], PALETTE[attribute >> 4 & 15]);
}

unsafe fn forget_shown(t: &mut Terminal, from: u32, count: u32) {
    ptr::write_bytes(t.shown.add(from as usize), 0xFF, count as usize);
}

unsafe fn draw_terminal(t: *mut Terminal, focused: bool) {
    let t = &mut *t;
    if t.width <= 0 {
        return;
    }
    let edge = if focused { FOCUS_EDGE } else { EDGE };
    if t.is_window != 0 {
        // its program draws the inside
        if t.repaint != 0 {
            let _guard = NoInterrupts::new();
            gfx::fill(t.x + BORDER, t.y + BORDER, t.width - 2 * BORDER, t.height - 2 * BORDER, PALETTE[0]);
            t.repaint = 0;
            t.redraw = 1;
        }
        gfx::frame(t.x, t.y, t.width, t.height, BORDER, edge);
        return;
    }
    let ox = t.x + INSET;
    let oy = t.y + INSET;
    let (columns, rows) = (t.columns, t.rows);
    let cells = columns * rows;
    if t.repaint != 0 {
        gfx::fill(t.x + BORDER, t.y + BORDER, t.width - 2 * BORDER, t.height - 2 * BORDER, PALETTE[0]);
        forget_shown(t, 0, cells);
        t.drawn_cursor = -1;
        t.scrolled = 0;
        t.repaint = 0;
    }
    gfx::frame(t.x, t.y, t.width, t.height, BORDER, edge);

    // Text that scrolled moves on the screen too: no need to redraw it.
    let lines = {
        let _guard = NoInterrupts::new();
        core::mem::replace(&mut t.scrolled, 0)
    };
    if lines >= rows {
        forget_shown(t, 0, cells);
        t.drawn_cursor = -1;
    } else if lines != 0 {
        gfx::scroll_up(ox, oy, columns as i32 * 8, rows as i32 * 16, lines as i32 * 16);
        ptr::copy(t.shown.add((lines * columns) as usize), t.shown, ((rows - lines) * columns) as usize);
        forget_shown(t, (rows - lines) * columns, lines * columns);
        t.drawn_cursor -= (lines * columns) as i32;
        if t.drawn_cursor >= 0 {
            *t.shown.add(t.drawn_cursor as usize) = 0xFFFF; // the cursor moved up with the text
        } else {
            t.drawn_cursor = -1;
        }
    }

    let cursor = if focused && t.row < rows && t.column < columns { (t.row * columns + t.column) as i32 } else { -1 };
    if cursor != t.drawn_cursor && t.drawn_cursor >= 0 {
        *t.shown.add(t.drawn_cursor as usize) = 0xFFFF; // rub out the old cursor
    }
    let mut cursor_dirty = cursor != t.drawn_cursor;
    for i in 0..cells {
        let cell = *t.cells.add(i as usize);
        let shown = t.shown.add(i as usize);
        if cell == *shown {
            continue;
        }
        draw_cell(ox + (i % columns) as i32 * 8, oy + (i / columns) as i32 * 16, cell);
        *shown = cell;
        cursor_dirty |= i as i32 == cursor;
    }
    if cursor >= 0 && cursor_dirty {
        let attribute = (*t.cells.add(cursor as usize) >> 8) as usize;
        let columns = columns as i32;
        gfx::fill(ox + cursor % columns * 8, oy + cursor / columns * 16 + 13, 8, 2, PALETTE[attribute & 15]);
    }
    t.drawn_cursor = cursor;
}

/// The status text, with a button per tile on the right.
unsafe fn draw_bar(d: &mut Desktop) {
    {
        let _guard = NoInterrupts::new();
        d.bar = d.status_text;
    }
    let buttons = COLUMNS - d.count * 3 - 1;
    for i in 0..d.count {
        let attribute: u16 = if i == d.focus { 0x90 } else if (*d.terms[i]).closing != 0 { 0x18 } else { 0x17 };
        let at = buttons + i * 3;
        d.bar[at] = b' ' as u16 | attribute << 8;
        d.bar[at + 2] = d.bar[at];
        d.bar[at + 1] = (b'1' + i as u8) as u16 | attribute << 8;
    }
    // a reminder of the help key, where the status text leaves room
    const REMINDER: &[u8] = b"Alt+H help";
    let start = buttons - 1 - REMINDER.len();
    if d.bar[start - 1..start + REMINDER.len()].iter().all(|&cell| cell & 0xFF == b' ' as u16) {
        for (cell, &c) in d.bar[start..].iter_mut().zip(REMINDER) {
            *cell = c as u16 | ((*cell >> 8 & 0xF0) | 0x0B) << 8;
        }
    }
    for i in 0..COLUMNS {
        if d.bar[i] != d.bar_shown[i] {
            draw_cell(i as i32 * 8, 0, d.bar[i]);
            d.bar_shown[i] = d.bar[i];
        }
    }
}

unsafe fn hide_pointer(d: &mut Desktop) {
    if !d.pointer_drawn {
        return;
    }
    for r in 0..POINTER_H {
        for c in 0..POINTER_W {
            gfx::put(d.pointer_x + c, d.pointer_y + r, d.under[(r * POINTER_W + c) as usize]);
        }
    }
    d.pointer_drawn = false;
}

unsafe fn show_pointer(d: &mut Desktop, x: i32, y: i32) {
    d.pointer_x = x;
    d.pointer_y = y;
    for (r, line) in POINTER.iter().enumerate() {
        let r = r as i32;
        for c in 0..POINTER_W {
            d.under[(r * POINTER_W + c) as usize] = gfx::get(x + c, y + r);
            match line.get(c as usize) {
                Some(b'X') => gfx::put(x + c, y + r, 0x000000),
                Some(b'.') => gfx::put(x + c, y + r, 0xFFFFFF),
                _ => {}
            }
        }
    }
    d.pointer_drawn = true;
}

unsafe fn draw_help(d: &mut Desktop) {
    const PANEL_W: i32 = 64 * 8;
    const PANEL_H: i32 = (HELP.len() as i32 + 4) * 16;
    let x = (WIDTH - PANEL_W) / 2;
    let y = (HEIGHT - PANEL_H) / 2;
    gfx::fill(x, y, PANEL_W, PANEL_H, PALETTE[0]);
    gfx::frame(x, y, PANEL_W, PANEL_H, BORDER, FOCUS_EDGE);
    for (i, line) in HELP.iter().enumerate() {
        let color = if i == 0 { FOCUS_EDGE } else { PALETTE[7] };
        gfx::text(x + 3 * 8, y + (i as i32 + 1) * 16 + 8, line, color, PALETTE[0]);
    }
    gfx::text(x + 3 * 8, y + PANEL_H - 24, b"Press Alt+H or click to close.", PALETTE[8], PALETTE[0]);
    d.help_drawn = true;
}

fn toggle_help(d: &mut Desktop) {
    d.help_shown = !d.help_shown;
    d.help_drawn = false;
    if !d.help_shown {
        d.relayout = true; // repaint what the panel covered
    }
}

unsafe fn mouse() -> MouseState {
    let mut m = MouseState { x: 0, y: 0, buttons: 0, events: 0 };
    c::mouse_get(&mut m);
    m
}

unsafe fn render(d: &mut Desktop) {
    let m = mouse();
    {
        let _guard = NoInterrupts::new(); // programs draw in their windows too
        hide_pointer(d);
        if d.relayout {
            layout(d);
        }
    }
    draw_bar(d);
    if d.help_shown {
        if !d.help_drawn {
            draw_help(d);
        }
    } else {
        for i in 0..d.count {
            draw_terminal(d.terms[i], i == d.focus);
        }
    }
    let _guard = NoInterrupts::new();
    if c::mouse_present() != 0 {
        show_pointer(d, m.x, m.y);
    }
}

/// Draws everything now: the system is halting.
#[no_mangle]
pub unsafe extern "C" fn desktop_panic() {
    if is_active() {
        render(d());
    }
}

// ---- terminals --------------------------------------------------------------

unsafe fn set_focus(d: &mut Desktop, i: usize) {
    if i >= d.count {
        return;
    }
    if d.zoomed && i != d.focus {
        d.relayout = true;
    }
    d.focus = i;
    console_focus(d.terms[i]);
}

extern "C" fn first_shell() {
    unsafe { crate::shell::shell_run(1) }
}

extern "C" fn next_shell() {
    unsafe { crate::shell::shell_run(0) }
}

/// A task running `entry` that prints in t, which hears when it ends.
unsafe fn start_shell(t: *mut Terminal, entry: extern "C" fn()) -> bool {
    // A new task prints where its creator does, so borrow the terminal.
    let me = c::task_current() as *mut TaskFields;
    let _guard = NoInterrupts::new();
    (*me).term = t;
    let shell = c::task_create(c"shell".as_ptr(), entry) as *mut TaskFields;
    (*me).term = null_mut();
    if !shell.is_null() {
        (*shell).wait = &mut (*t).shell_ended;
    }
    !shell.is_null()
}

unsafe fn open_terminal(d: &mut Desktop) -> *mut Terminal {
    if d.count == MAX_TERMINALS {
        return null_mut();
    }
    let t = console_new_terminal(80, 25);
    if t.is_null() {
        return t;
    }
    (*t).number = d.count as u8;
    d.terms[d.count] = t;
    d.count += 1;
    d.zoomed = false;
    set_focus(d, d.count - 1);
    layout(d); // size it before its shell prints
    if !start_shell(t, next_shell) {
        (*t).closing = 1;
        (*t).shell_ended.done = 1;
    }
    t
}

struct Finder {
    t: *mut Terminal,
    ids: [u32; 32],
    n: usize,
}

extern "C" fn find_tasks(task: *const TaskHead, context: *mut c_void) {
    unsafe {
        let f = &mut *(context as *mut Finder);
        let task = &*(task as *const TaskFields);
        if task.term == f.t && task.head.state != TASK_DEAD && f.n < f.ids.len() {
            f.ids[f.n] = task.head.id;
            f.n += 1;
        }
    }
}

/// Once a closing terminal's shell has ended: stop what it started, free it.
unsafe fn reap(d: &mut Desktop, i: usize) {
    let t = d.terms[i];
    process_terminal_closed(t);
    let mut f = Finder { t, ids: [0; 32], n: 0 };
    c::task_for_each(find_tasks, &mut f as *mut Finder as *mut c_void);
    for &id in &f.ids[..f.n] {
        c::task_kill(id);
    }
    {
        let _guard = NoInterrupts::new(); // the mouse interrupt looks at terms[]
        d.terms.copy_within(i + 1..d.count, i);
        d.count -= 1;
        if d.captured == t {
            d.captured = null_mut();
        }
    }
    c::kfree((*t).start_command as *mut c_void);
    console_free_terminal(t);
    d.zoomed = false;
    d.relayout = true;
    let next = if d.focus > i || d.focus >= d.count { d.focus.saturating_sub(1) } else { d.focus };
    if d.count != 0 {
        set_focus(d, next);
    } else {
        console_focus(null_mut());
    }
    d.bar_shown = [0xFFFF; COLUMNS];
}

unsafe fn close_terminal(t: *mut Terminal) {
    let t = &mut *t;
    if t.is_window != 0 {
        // ask the program; stop it if it hasn't gone in 3 s
        if t.close_asked == 0 {
            t.close_deadline = c::timer_ticks() + 3 * c::TIMER_HZ;
            t.close_asked = 1;
        }
        return;
    }
    if t.closing != 0 {
        return;
    }
    t.closing = 1;
    process_terminal_closed(t); // its programs end; the shell sees `closing`
    keyboard_wake_terminal(t);
}

unsafe fn handle(d: &mut Desktop, key: i32) {
    if key == b'h' as i32 {
        return toggle_help(d);
    }
    if d.help_shown {
        toggle_help(d); // any desktop key closes it first
    }
    let count = d.count.max(1);
    match key {
        0x0A => {
            open_terminal(d);
        }
        0x71 /* q */ => {
            if d.count != 0 {
                close_terminal(d.terms[d.focus]);
            }
        }
        0x09 | KEY_RIGHT | KEY_DOWN => set_focus(d, (d.focus + 1) % count),
        KEY_BACKTAB | KEY_LEFT | KEY_UP => set_focus(d, (d.focus + count - 1) % count),
        0x66 /* f */ => {
            d.zoomed = !d.zoomed && d.count > 1;
            d.relayout = true;
        }
        0x6D /* m */ => {
            if d.focus > 0 {
                {
                    let _guard = NoInterrupts::new();
                    d.terms.swap(0, d.focus);
                }
                set_focus(d, 0);
                d.relayout = true;
            }
        }
        0x31..=0x38 /* 1 .. 8 */ => set_focus(d, (key - 0x31) as usize),
        _ => {}
    }
}

unsafe fn click(d: &mut Desktop, x: i32, y: i32) {
    if d.help_shown {
        return toggle_help(d);
    }
    if y < BAR {
        // a tile's button on the status bar
        let buttons = (COLUMNS - d.count * 3 - 1) as i32;
        if x / 8 >= buttons {
            set_focus(d, ((x / 8 - buttons) / 3) as usize);
        }
        return;
    }
    for i in 0..d.count {
        let t = &*d.terms[i];
        if t.width > 0 && x >= t.x && x < t.x + t.width && y >= t.y && y < t.y + t.height {
            set_focus(d, i);
        }
    }
}

// ---- program windows --------------------------------------------------------

/// A new terminal that runs `command`; -1 if there is no desktop or no room.
#[no_mangle]
pub unsafe extern "C" fn desktop_request_terminal(command: *const c_char) -> i32 {
    let d = d();
    if !d.active || d.count == MAX_TERMINALS {
        return -1;
    }
    let n = c::cstr(command).len() + 1;
    let copy = c::kmalloc(n) as *mut c_char;
    if copy.is_null() {
        return -1;
    }
    ptr::copy_nonoverlapping(command, copy, n);
    let old = {
        let _guard = NoInterrupts::new();
        core::mem::replace(&mut d.requested, copy)
    };
    c::kfree(old as *mut c_void);
    0
}

/// A tile for a program to draw in; 0 when there is no desktop or no room.
#[no_mangle]
pub unsafe extern "C" fn desktop_window_open(owner: *mut Task) -> *mut Terminal {
    let d = d();
    if !d.active {
        return null_mut();
    }
    let t = c::kzalloc(size_of::<Terminal>()) as *mut Terminal;
    if t.is_null() {
        return t;
    }
    (*t).is_window = 1;
    (*t).owner = owner;
    (*t).drawn_cursor = -1;
    let guard = NoInterrupts::new();
    if d.count + d.pending_count >= MAX_TERMINALS {
        drop(guard);
        c::kfree(t as *mut c_void);
        return null_mut();
    }
    d.pending[d.pending_count] = t; // the desktop task gives it a tile
    d.pending_count += 1;
    t
}

unsafe fn adopt_windows(d: &mut Desktop) {
    let added = {
        let _guard = NoInterrupts::new();
        for i in 0..d.pending_count {
            d.terms[d.count] = d.pending[i];
            d.count += 1;
        }
        core::mem::replace(&mut d.pending_count, 0)
    };
    if added != 0 {
        d.zoomed = false;
        set_focus(d, d.count - 1);
        d.relayout = true;
    }
}

/// By the program, or it ended: the desktop frees the tile.
#[no_mangle]
pub unsafe extern "C" fn desktop_window_closed(t: *mut Terminal) {
    let _guard = NoInterrupts::new();
    (*t).owner = null_mut();
    (*t).closing = 1;
    ptr::write_volatile(&mut (*t).shell_ended.done, 1);
}

fn inside(v: i32, limit: i32) -> bool {
    v >= 0 && v < limit
}

/// Bresenham's line, one pixel at a time, clipped to the window.
unsafe fn window_line(ox: i32, oy: i32, cw: i32, ch: i32, d: &WindowDraw) {
    let (mut x, mut y) = (d.x, d.y);
    let (dx, dy) = ((d.w - x).abs(), (d.h - y).abs());
    let sx = if d.w < x { -1 } else { 1 };
    let sy = if d.h < y { -1 } else { 1 };
    let mut error = dx - dy;
    for _ in 0..4096 {
        if inside(x, cw) && inside(y, ch) {
            gfx::put(ox + x, oy + y, d.color);
        }
        if x == d.w && y == d.h {
            break;
        }
        let e2 = 2 * error;
        if e2 > -dy {
            error -= dy;
            x += sx;
        }
        if e2 < dx {
            error += dx;
            y += sy;
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn desktop_window_draw(t: *mut Terminal, draws: *const WindowDraw, n: u32) {
    let desk = d();
    let t = &*t;
    let _guard = NoInterrupts::new();
    if t.width <= 0 || t.repaint != 0 || desk.help_shown {
        return; // a redraw event is on its way
    }
    let ox = t.x + INSET;
    let oy = t.y + INSET;
    let cw = t.width - 2 * INSET;
    let ch = t.height - 2 * INSET;
    let shown = desk.pointer_drawn;
    let (px, py) = (desk.pointer_x, desk.pointer_y);
    if shown {
        hide_pointer(desk);
    }
    for d in core::slice::from_raw_parts(draws, n as usize) {
        match d.op {
            DRAW_FILL => {
                let (x0, y0) = (d.x.max(0), d.y.max(0));
                let (x1, y1) = ((d.x + d.w).min(cw), (d.y + d.h).min(ch));
                if x1 > x0 && y1 > y0 {
                    gfx::fill(ox + x0, oy + y0, x1 - x0, y1 - y0, d.color);
                }
            }
            DRAW_LINE => window_line(ox, oy, cw, ch, d),
            DRAW_TEXT => {
                for k in 0..d.length as i32 {
                    let x = d.x + k * 8;
                    if x >= 0 && x + 8 <= cw && d.y >= 0 && d.y + 16 <= ch {
                        gfx::glyph(ox + x, oy + d.y, *d.text.add(k as usize), d.color, d.background);
                    }
                }
            }
            _ => {}
        }
    }
    if shown {
        show_pointer(desk, px, py);
    }
}

/// The next event, waiting up to timeout_ms (0xFFFFFFFF: forever); 0 if none came.
#[no_mangle]
pub unsafe extern "C" fn desktop_window_wait(t: *mut Terminal, e: *mut WindowEvent, timeout_ms: u32) -> i32 {
    let start = c::timer_milliseconds();
    loop {
        let event = {
            let _guard = NoInterrupts::new();
            let t = &mut *t;
            let mut e = NO_EVENT;
            if t.redraw != 0 && t.width > 0 {
                e.kind = EVENT_REDRAW;
                e.x = (t.width - 2 * INSET) as i16;
                e.y = (t.height - 2 * INSET) as i16;
                t.redraw = 0;
            } else if t.close_asked != 0 && t.close_sent == 0 {
                e.kind = EVENT_CLOSE;
                t.close_sent = 1;
            } else if t.event_tail != t.event_head {
                e = t.events[t.event_tail as usize];
                t.event_tail = (t.event_tail + 1) % WINDOW_EVENTS;
            } else if t.tail != t.head {
                // typed while it had the focus
                e.kind = EVENT_KEY;
                e.key = t.keys[t.tail as usize] as u16;
                t.tail = (t.tail + 1) % TERMINAL_KEYS;
            }
            e
        };
        *e = event;
        if event.kind != 0 {
            return 1;
        }
        if timeout_ms != u32::MAX && c::timer_milliseconds().wrapping_sub(start) >= timeout_ms {
            return 0;
        }
        c::task_sleep(10);
    }
}

unsafe fn push_event(t: &mut Terminal, kind: u16, x: i32, y: i32, buttons: u32) {
    let last = ((t.event_head + WINDOW_EVENTS - 1) % WINDOW_EVENTS) as usize;
    if kind == EVENT_MOUSE_MOVE && t.event_head != t.event_tail &&
        t.events[last].kind == EVENT_MOUSE_MOVE && t.events[last].buttons == buttons {
        t.events[last].x = x as i16; // only the latest position matters
        t.events[last].y = y as i16;
        return;
    }
    let next = (t.event_head + 1) % WINDOW_EVENTS;
    if next == t.event_tail {
        return;
    }
    t.events[t.event_head as usize] = WindowEvent { kind, key: 0, x: x as i16, y: y as i16, buttons };
    t.event_head = next;
}

/// Every mouse packet (an interrupt): to the window under the pointer, or
/// the one a button was pressed in until it is let go.
extern "C" fn desktop_mouse() -> i32 {
    unsafe {
        let d = d();
        let m = mouse();
        let mut t = d.captured;
        for &w in &d.terms[..d.count] {
            if !t.is_null() {
                break;
            }
            let w_ = &*w;
            if w_.is_window != 0 && w_.width > 0 && m.x >= w_.x + INSET && m.x < w_.x + w_.width - INSET &&
                m.y >= w_.y + INSET && m.y < w_.y + w_.height - INSET {
                t = w;
            }
        }
        if !t.is_null() && (*t).closing == 0 {
            let pressed = m.buttons & !d.mouse_buttons;
            let released = d.mouse_buttons & !m.buttons;
            let kind = if pressed != 0 { EVENT_MOUSE_DOWN } else if released != 0 { EVENT_MOUSE_UP } else { EVENT_MOUSE_MOVE };
            push_event(&mut *t, kind, m.x - ((*t).x + INSET), m.y - ((*t).y + INSET), m.buttons);
        }
        d.captured = if m.buttons != 0 { t } else { null_mut() };
        d.mouse_buttons = m.buttons;
        keyboard_wake()
    }
}

/// Graphics mode and the first terminal; 0 when there is no graphics adapter.
#[no_mangle]
pub unsafe extern "C" fn desktop_start() -> i32 {
    // Keep the boot messages: VGA text memory is gone in graphics mode.
    const LOG_ROWS: usize = 24;
    static mut BOOT_LOG: [u16; 80 * LOG_ROWS] = [0; 80 * LOG_ROWS];
    let log = &mut *addr_of_mut!(BOOT_LOG);
    let text = &*console_text_terminal();
    let log_row = (text.row - text.top) as usize;
    ptr::copy_nonoverlapping(text.cells.add((text.top * text.columns) as usize), log.as_mut_ptr(), log.len());
    if !gfx::init(WIDTH as u32, HEIGHT as u32) {
        return 0;
    }
    let d = d();
    d.active = true;
    console_status_to(d.status_text.as_mut_ptr(), COLUMNS as u32);
    console_status(c" Yiadom OS".as_ptr());
    d.bar_shown = [0xFFFF; COLUMNS];
    mouse_set_bounds(WIDTH as u32, HEIGHT as u32);
    mouse_on_event(desktop_mouse);

    // The first terminal starts with the boot messages from text mode.
    let t = console_new_terminal(80, 25);
    if t.is_null() {
        d.active = false;
        return 0;
    }
    d.terms[0] = t;
    d.count = 1;
    console_focus(t);
    layout(d);
    let t = &mut *t;
    for r in 0..LOG_ROWS.min(t.rows as usize) {
        for column in 0..80.min(t.columns as usize) {
            *t.cells.add(r * t.columns as usize + column) = log[r * 80 + column];
        }
    }
    t.row = (log_row as u32).min(t.rows - 1);
    t.column = 0;
    c::kprintf(c"  [ ok ] Desktop %ux%u; Alt+H shows the desktop keys\n\n".as_ptr(), WIDTH, HEIGHT);
    start_shell(t, first_shell);
    1
}

/// Draws and handles keys, forever (the boot task).
#[no_mangle]
pub unsafe extern "C" fn desktop_run() -> ! {
    let d = d();
    let mut last_buttons = 0;
    loop {
        while ptr::read_volatile(&d.hot_tail) != ptr::read_volatile(&d.hot_head) {
            handle(d, d.hotkeys[d.hot_tail] as i32);
            ptr::write_volatile(&mut d.hot_tail, (d.hot_tail + 1) % d.hotkeys.len());
        }
        let m = mouse();
        if m.buttons & MOUSE_LEFT != 0 && last_buttons & MOUSE_LEFT == 0 {
            click(d, m.x, m.y);
        }
        last_buttons = m.buttons;
        adopt_windows(d);
        let command = {
            let _guard = NoInterrupts::new();
            core::mem::replace(&mut d.requested, null_mut())
        };
        if !command.is_null() {
            if d.help_shown {
                toggle_help(d);
            }
            let t = open_terminal(d);
            if !t.is_null() && (*t).closing == 0 {
                (*t).start_command = command;
            } else {
                c::kfree(command as *mut c_void);
            }
        }
        for i in (0..d.count).rev() {
            let t = &mut *d.terms[i];
            {
                let _guard = NoInterrupts::new();
                if t.is_window != 0 && t.close_asked != 0 && t.closing == 0 && !t.owner.is_null() &&
                    c::timer_ticks().wrapping_sub(t.close_deadline) as i32 > 0 {
                    task_finish(t.owner, -9); // it ignored the close: stop it
                }
            }
            if t.closing != 0 && ptr::read_volatile(&t.shell_ended.done) != 0 {
                reap(d, i);
            }
        }
        render(d);
        c::task_sleep(FRAME_MS);
    }
}
