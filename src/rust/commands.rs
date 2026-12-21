//! The shell's built-in commands (src/commands.h), and the status bar task.
//!
//! Each command gets its words (argv[0] is its name) as C strings, prints
//! with the C kprintf so the wording and layout stay exactly the same, and
//! reports a failure through shell::set_status.
use crate::c::{self, cstr, kprintf, CpuInfo, HeapStats, MouseState, Node, RtcTime, StoreInfo, TaskHead};
use crate::shell::{self, cwd};
use core::ffi::{c_char, c_void, CStr};
use core::ptr::{addr_of, null, null_mut};

const ERROR_COLOR: u8 = 0x0C;
const HEADING_COLOR: u8 = 0x0E;

pub type Args<'a> = &'a [*mut c_char];

/// Texts are kept as plain C string pointers (half the size of &CStr).
pub struct Command {
    pub name: Text,
    pub group: Text,
    pub usage: Text,
    pub help: Text,
    pub run: unsafe fn(Args),
}

#[derive(Clone, Copy, PartialEq)]
pub struct Text(*const c_char);
unsafe impl Sync for Text {}

impl Text {
    pub fn as_ptr(self) -> *const c_char {
        self.0
    }
    pub fn to_bytes(self) -> &'static [u8] {
        unsafe { cstr(self.0) }
    }
}

macro_rules! command {
    ($name:literal, $group:literal, $usage:literal, $help:literal, $run:expr) => {
        Command { name: Text($name.as_ptr()), group: Text($group.as_ptr()), usage: Text($usage.as_ptr()), help: Text($help.as_ptr()), run: $run }
    };
}

pub static COMMANDS: [Command; 28] = [
    command!(c"cd", c"Files", c"cd [path]", c"Change the current folder (default: /home).", cmd_cd),
    command!(c"pwd", c"Files", c"pwd", c"Print the current folder.", cmd_pwd),
    command!(c"date", c"Time", c"date", c"Show the date and time from the real-time clock.", cmd_date),
    command!(c"uptime", c"Time", c"uptime", c"Time since boot.", cmd_uptime),
    command!(c"calc", c"Time", c"calc expression", c"Integer arithmetic: + - * / % ( ), hex like 0xFF.", cmd_calc),
    command!(c"sleep", c"Time", c"sleep milliseconds", c"Pause the shell.", cmd_sleep),
    command!(c"uname", c"System", c"uname", c"Show the OS version.", cmd_uname),
    command!(c"cpu", c"System", c"cpu", c"Show the processor model and features.", cmd_cpu),
    command!(c"mem", c"System", c"mem", c"Show memory, heap and file usage.", cmd_mem),
    command!(c"ps", c"System", c"ps", c"List running tasks.", cmd_ps),
    command!(c"spawn", c"System", c"spawn [counter|spinner]", c"Start a demo task: counter finishes after 5 s, spinner runs until killed.", cmd_spawn),
    command!(c"kill", c"System", c"kill id | kill %job", c"Stop a task, or a background job by its number.", cmd_kill),
    command!(c"jobs", c"Programs", c"jobs", c"List programs running in the background (start one with: name &).", cmd_jobs),
    command!(c"fg", c"Programs", c"fg [job]", c"Bring a background program (the newest if no number) to the front, e.g. so it can read the keyboard.", cmd_fg),
    command!(c"mouse", c"System", c"mouse", c"Try the mouse: a highlighted cell follows it; left button paints, right erases.", cmd_mouse),
    command!(c"color", c"System", c"color 0xBF", c"Set text color: B = background, F = foreground (0-F).", cmd_color),
    command!(c"heaptest", c"System", c"heaptest", c"Stress-test the kernel heap.", cmd_heaptest),
    command!(c"crash", c"System", c"crash [null]", c"Trigger a CPU exception to see the panic screen.", cmd_crash),
    command!(c"sync", c"System", c"sync", c"Save all files to disk now (this also happens automatically).", cmd_sync),
    command!(c"df", c"System", c"df", c"Show disk size and how much is saved.", cmd_df),
    command!(c"reboot", c"System", c"reboot", c"Restart the machine.", cmd_reboot),
    command!(c"shutdown", c"System", c"shutdown", c"Power off (QEMU).", cmd_shutdown),
    command!(c"help", c"Shell", c"help [command]", c"List commands or explain one.", cmd_help),
    command!(c"clear", c"Shell", c"clear", c"Clear the screen (also Ctrl+L).", cmd_clear),
    command!(c"history", c"Shell", c"history", c"Show recent commands (Up/Down recall them).", cmd_history),
    command!(c"sh", c"Shell", c"sh file [args...]", c"Run a script: each line as if typed. # comments, $1..$9 arguments, $? the last status, exit [n] leaves it. /etc/startup runs at boot.", shell::cmd_sh),
    command!(c"set", c"Shell", c"set [name [value...]]", c"Set a variable, used as $name; 'set name' removes it, 'set' lists them.", shell::cmd_set),
    command!(c"exit", c"Shell", c"exit [status]", c"Leave the running script.", shell::cmd_exit),
];

pub fn find(name: &[u8]) -> Option<&'static Command> {
    COMMANDS.iter().find(|c| c.name.to_bytes() == name)
}

// ---- helpers ----------------------------------------------------------------

/// Prints "command: what: why" (or "command: why") in red.
unsafe fn fail(command: &CStr, what: *const c_char, why: *const c_char) {
    let saved = c::console_get_color();
    c::console_set_color(ERROR_COLOR);
    if what.is_null() {
        kprintf(c"%s: %s\n".as_ptr(), command.as_ptr(), why);
    } else {
        kprintf(c"%s: %s: %s\n".as_ptr(), command.as_ptr(), what, why);
    }
    c::console_set_color(saved);
}

unsafe fn usage(name: &CStr) {
    if let Some(command) = find(name.to_bytes()) {
        kprintf(c"usage: %s\n".as_ptr(), command.usage.as_ptr());
    }
}

/// Decimal, or hex after 0x.
fn parse_number(text: &[u8]) -> Option<u32> {
    let (digits, base) = match text {
        [b'0', b'x' | b'X', rest @ ..] => (rest, 16),
        _ => (text, 10),
    };
    if digits.is_empty() {
        return None;
    }
    let mut value: u32 = 0;
    for &d in digits {
        let digit = match d {
            b'0'..=b'9' => d - b'0',
            b'a'..=b'f' if base == 16 => d - b'a' + 10,
            b'A'..=b'F' if base == 16 => d - b'A' + 10,
            _ => return None,
        } as u32;
        value = value.wrapping_mul(base).wrapping_add(digit);
    }
    Some(value)
}

unsafe fn arg(args: Args<'_>, i: usize) -> &[u8] {
    args.get(i).map_or(&[][..], |&a| cstr(a))
}

unsafe fn format_uptime(out: &mut [u8; 16]) {
    let seconds = c::timer_ticks() / c::TIMER_HZ;
    c::ksnprintf(out.as_mut_ptr() as *mut c_char, out.len(), c"%02u:%02u:%02u".as_ptr(), seconds / 3600, seconds / 60 % 60, seconds % 60);
}

/// Writes bytes that have no NUL at the end.
unsafe fn write_bytes(mut data: &[u8]) {
    let mut chunk = [0u8; 256];
    while !data.is_empty() {
        let n = data.len().min(chunk.len() - 1);
        chunk[..n].copy_from_slice(&data[..n]);
        chunk[n] = 0;
        c::console_write(chunk.as_ptr() as *const c_char);
        data = &data[n..];
    }
}

// ---- background tasks -------------------------------------------------------

extern "C" fn status_task() {
    let mut uptime = [0u8; 16];
    let mut text = [0u8; c::MAX_COLUMNS + 1];
    let mut now = RtcTime { year: 0, month: 0, day: 0, hour: 0, minute: 0, second: 0, weekday: 0 };
    loop {
        unsafe {
            c::rtc_read(&mut now);
            format_uptime(&mut uptime);
            c::ksnprintf(
                text.as_mut_ptr() as *mut c_char,
                text.len(),
                c" Yiadom OS   %02u:%02u:%02u   up %s   %u tasks   %u KiB free".as_ptr(),
                now.hour,
                now.minute,
                now.second,
                uptime.as_ptr(),
                c::task_count(),
                c::pmm_free_bytes() / 1024,
            );
            c::console_status(text.as_ptr() as *const c_char);
            c::task_sleep(250);
        }
    }
}

extern "C" fn counter_task() {
    unsafe {
        let id = (*(c::task_current() as *const TaskHead)).id;
        for _ in 0..5 {
            c::task_sleep(1000);
        }
        kprintf(c"\n[task %u] counter finished after 5 seconds\n".as_ptr(), id);
    }
}

static mut SPIN_COUNTER: u32 = 0;

extern "C" fn spinner_task() {
    loop {
        // never yields: only the timer can take the CPU away
        unsafe {
            let p = core::ptr::addr_of_mut!(SPIN_COUNTER);
            p.write_volatile(p.read_volatile().wrapping_add(1));
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn commands_start_background() {
    c::task_create(c"status".as_ptr(), status_task);
}

#[no_mangle]
pub unsafe extern "C" fn commands_print_banner() {
    let motd = crate::fs::fs_lookup(null_mut(), c"/etc/motd".as_ptr());
    if !motd.is_null() && (*motd).is_dir == 0 && (*motd).size != 0 {
        write_bytes(core::slice::from_raw_parts((*motd).data, (*motd).size as usize));
    }
    kprintf(c"Type 'help' to see what you can do.\n\n".as_ptr());
}

// ---- shell commands ---------------------------------------------------------

unsafe fn cmd_help(args: Args) {
    if args.len() > 1 {
        if let Some(command) = find(arg(args, 1)) {
            kprintf(c"usage: %s\n%s\n".as_ptr(), command.usage.as_ptr(), command.help.as_ptr());
            return;
        }
        let about = c::process_program_help(args[1]);
        if !about.is_null() {
            kprintf(c"%s\n(a program in /bin)\n".as_ptr(), about);
        } else {
            fail(c"help", args[1], c"no such command".as_ptr());
        }
        return;
    }
    let groups = [c"Files", c"Time", c"System", c"Shell", c"Programs"];
    let groups = groups.map(|g| Text(g.as_ptr()));
    let bin = crate::fs::fs_lookup(cwd(), c"/bin".as_ptr());
    for (g, group) in groups.iter().enumerate() {
        let saved = c::console_get_color();
        c::console_set_color(HEADING_COLOR);
        kprintf(c"%-9s".as_ptr(), group.as_ptr());
        c::console_set_color(saved);
        let mut column = 9;
        let mut show = |name: *const c_char, length: usize| {
            if column + length + 1 > 79 {
                kprintf(c"\n         ".as_ptr());
                column = 9;
            }
            kprintf(c"%s ".as_ptr(), name);
            column += length + 1;
        };
        for command in COMMANDS.iter().filter(|c| c.group.to_bytes() == group.to_bytes()) {
            show(command.name.as_ptr(), command.name.to_bytes().len());
        }
        // Programs in /bin, which run in ring 3 with their own memory.
        let mut node: *const Node = if g == 4 && !bin.is_null() { (*bin).children } else { null() };
        while !node.is_null() {
            if (*node).is_dir == 0 {
                show((*node).name.as_ptr() as *const c_char, cstr((*node).name.as_ptr() as *const c_char).len());
            }
            node = (*node).next;
        }
        kprintf(c"\n".as_ptr());
    }
    kprintf(
        c"\n'help <command>' explains one. 'command > file' saves output, >> appends,\n\
< file feeds a file in, and a | b sends a's output into b.\n\
Keys: Up/Down history, Left/Right/Home/End edit, Tab completes, Ctrl+L clears.\n\
Programs run in their own protected memory; Ctrl+C stops one,\n\
'name &' runs one in the background (see jobs, fg, kill %%1).\n"
            .as_ptr(),
    );
    if c::desktop_active() != 0 {
        kprintf(
            c"Desktop: Alt+Shift+Enter new terminal, Alt+Q or exit closes one, Alt+Tab/arrows/1-8\n\
or a click moves between them, Alt+M makes one the main, Alt+F full screen.\n\
Alt+H shows all the desktop keys. Try 'clock &', 'paint &' or 'snake'.\n"
                .as_ptr(),
        );
    }
}

unsafe fn cmd_clear(_: Args) {
    c::console_clear();
}

unsafe fn cmd_history(_: Args) {
    let first = shell::history_first_number();
    for i in 0..shell::history_size() {
        kprintf(c"%4u  %s\n".as_ptr(), first + i, shell::history_get(i));
    }
}

// ---- files ------------------------------------------------------------------

unsafe fn cmd_cd(args: Args) {
    let path = if args.len() > 1 { args[1] as *const c_char } else { c"/home".as_ptr() };
    let node = crate::fs::fs_lookup(cwd(), path);
    if node.is_null() {
        fail(c"cd", path, crate::fs::fs_error(1));
    } else if (*node).is_dir == 0 {
        fail(c"cd", path, crate::fs::fs_error(3));
    } else {
        crate::fs::fs_keep(cwd(), node);
        shell::set_cwd(node);
    }
}

unsafe fn cmd_pwd(_: Args) {
    let mut path = [0u8; 256];
    crate::fs::fs_path(cwd(), path.as_mut_ptr() as *mut c_char, path.len());
    kprintf(c"%s\n".as_ptr(), path.as_ptr());
}

// ---- time -------------------------------------------------------------------

unsafe fn cmd_date(_: Args) {
    const MONTHS: [&CStr; 12] = [
        c"January", c"February", c"March", c"April", c"May", c"June", c"July", c"August", c"September", c"October", c"November", c"December",
    ];
    let mut t = RtcTime { year: 0, month: 1, day: 0, hour: 0, minute: 0, second: 0, weekday: 0 };
    c::rtc_read(&mut t);
    let month = MONTHS[(t.month.max(1) as usize - 1).min(11)];
    kprintf(
        c"%s %u %s %u, %02u:%02u:%02u (real-time clock, usually UTC)\n".as_ptr(),
        c::rtc_weekday_name(t.weekday),
        t.day,
        month.as_ptr(),
        t.year,
        t.hour,
        t.minute,
        t.second,
    );
}

unsafe fn cmd_uptime(_: Args) {
    let mut text = [0u8; 16];
    format_uptime(&mut text);
    kprintf(c"up %s (%u timer ticks at %u Hz)\n".as_ptr(), text.as_ptr(), c::timer_ticks(), c::TIMER_HZ);
}

unsafe fn cmd_calc(args: Args) {
    if args.len() < 2 {
        return usage(c"calc");
    }
    let mut expression = [0u8; 256];
    let mut at = 0;
    for (i, &a) in args[1..].iter().enumerate() {
        if i > 0 && at + 1 < expression.len() {
            expression[at] = b' ';
            at += 1;
        }
        for &b in cstr(a) {
            if at + 1 < expression.len() {
                expression[at] = b;
                at += 1;
            }
        }
    }
    let mut result = 0i32;
    let mut error: *const c_char = null();
    if crate::calc::calc_evaluate(expression.as_ptr() as *const c_char, &mut result, &mut error) != 0 {
        fail(c"calc", null(), error);
    } else {
        kprintf(c"= %d  (0x%X)\n".as_ptr(), result, result as u32);
    }
}

unsafe fn cmd_sleep(args: Args) {
    match parse_number(arg(args, 1)) {
        Some(ms) if args.len() > 1 => c::task_sleep(ms),
        _ => usage(c"sleep"),
    }
}

// ---- system -----------------------------------------------------------------

unsafe fn cmd_uname(_: Args) {
    let built = option_env!("YIADOM_BUILT").unwrap_or("at an unknown time").as_bytes();
    let mut text = [0u8; 40];
    let n = built.len().min(text.len() - 1);
    text[..n].copy_from_slice(&built[..n]);
    kprintf(c"Yiadom OS %s i686 (built %s)\n".as_ptr(), c"0.3".as_ptr(), text.as_ptr());
}

unsafe fn cmd_cpu(_: Args) {
    let mut info: CpuInfo = core::mem::zeroed();
    c::cpu_identify(&mut info);
    if info.has_cpuid == 0 {
        kprintf(c"This CPU does not support CPUID.\n".as_ptr());
        return;
    }
    let mut features = [0u8; 256];
    c::cpu_feature_list(&info, features.as_mut_ptr() as *mut c_char, features.len() as u32);
    kprintf(c"Vendor    %s\n".as_ptr(), info.vendor.as_ptr());
    if info.brand[0] != 0 {
        kprintf(c"Model     %s\n".as_ptr(), info.brand.as_ptr());
    }
    kprintf(c"Family    %u, model %u, stepping %u\n".as_ptr(), info.family, info.model, info.stepping);
    kprintf(c"Features  %s\n".as_ptr(), features.as_ptr());
}

unsafe fn usage_totals() -> (u32, u32, u32) {
    let (mut files, mut dirs, mut bytes) = (0, 0, 0);
    crate::fs::fs_usage(crate::fs::fs_root(), &mut files, &mut dirs, &mut bytes);
    (files, dirs, bytes)
}

unsafe fn cmd_mem(_: Args) {
    let mut h = HeapStats { mapped_bytes: 0, used_bytes: 0, free_bytes: 0, blocks: 0 };
    c::heap_get_stats(&mut h);
    let (total, free) = (c::pmm_total_bytes(), c::pmm_free_bytes());
    let (files, dirs, bytes) = usage_totals();
    let (start, end) = (addr_of!(c::kernel_start) as u32, addr_of!(c::kernel_end) as u32);
    kprintf(c"Physical  %u KiB total, %u KiB used, %u KiB free\n".as_ptr(), total / 1024, (total - free) / 1024, free / 1024);
    kprintf(c"Kernel    %p-%p, %u KiB\n".as_ptr(), start, end, (end - start) / 1024);
    kprintf(c"Heap      %u KiB mapped, %u bytes in use, %u bytes free, %u blocks\n".as_ptr(), h.mapped_bytes / 1024, h.used_bytes, h.free_bytes, h.blocks);
    kprintf(c"Files     %u files in %u folders, %u bytes\n".as_ptr(), files, dirs, bytes);
}

extern "C" fn print_task(t: *const TaskHead, _: *mut c_void) {
    unsafe {
        let t = &*t;
        kprintf(c"%4u  %-9s %8u  %s\n".as_ptr(), t.id, c::task_state_name(t.state), t.cpu_ticks * (1000 / c::TIMER_HZ), t.name.as_ptr());
    }
}

unsafe fn cmd_ps(_: Args) {
    kprintf(c"  ID  STATE      CPU ms  NAME\n".as_ptr());
    c::task_for_each(print_task, null_mut());
}

unsafe fn cmd_spawn(args: Args) {
    let spinner = arg(args, 1) == b"spinner";
    let name = if spinner { c"spinner" } else { c"counter" };
    let t = c::task_create(name.as_ptr(), if spinner { spinner_task } else { counter_task });
    if t.is_null() {
        fail(c"spawn", null(), c"out of memory".as_ptr());
    } else {
        kprintf(c"Started task %u (%s)\n".as_ptr(), (*(t as *const TaskHead)).id, name.as_ptr());
    }
}

unsafe fn cmd_kill(args: Args) {
    let a = arg(args, 1);
    if let [b'%', job @ ..] = a {
        match parse_number(job) {
            None => usage(c"kill"),
            Some(id) => {
                if c::process_kill_job(id) == 0 {
                    fail(c"kill", args[1], c"no such running job (see 'jobs')".as_ptr());
                }
            }
        }
        return;
    }
    let Some(id) = parse_number(a).filter(|_| args.len() > 1) else {
        return usage(c"kill");
    };
    if c::task_kill(id) != 0 {
        kprintf(c"Killed task %u\n".as_ptr(), id);
    } else {
        fail(c"kill", args[1], c"no such task, or it cannot be killed".as_ptr());
    }
}

unsafe fn cmd_jobs(_: Args) {
    c::process_list_jobs();
}

unsafe fn cmd_fg(args: Args) {
    let mut number = 0;
    if args.len() > 1 {
        let a = arg(args, 1);
        match parse_number(a.strip_prefix(b"%").unwrap_or(a)) {
            Some(n) => number = n,
            None => return usage(c"fg"),
        }
    }
    if c::process_foreground_job(number) == -1 {
        fail(c"fg", if args.len() > 1 { args[1] } else { null_mut() }, c"no such job (see 'jobs')".as_ptr());
    }
}

// A mouse tester: the pointer is a highlighted cell; the left button
// paints, the right one erases, any key leaves.
static mut MOUSE_SEEN: u32 = 0;

extern "C" fn mouse_moved() -> i32 {
    unsafe {
        let mut m = MouseState { x: 0, y: 0, buttons: 0, events: 0 };
        c::mouse_get(&mut m);
        let seen = core::ptr::addr_of_mut!(MOUSE_SEEN);
        if m.events == *seen {
            return 0;
        }
        *seen = m.events;
        1
    }
}

unsafe fn cmd_mouse(_: Args) {
    if c::mouse_present() == 0 {
        kprintf(c"No PS/2 mouse found.\n".as_ptr());
        return;
    }
    let (mut columns, mut rows) = (0u32, 0u32);
    c::console_size(&mut columns, &mut rows);
    rows -= 1; // the last row explains the keys
    let cells = (columns * rows) as usize;
    let canvas = c::kmalloc(cells) as *mut u8;
    if canvas.is_null() {
        return;
    }
    let canvas = core::slice::from_raw_parts_mut(canvas, cells);
    canvas.fill(b' ');
    c::console_clear();
    let (mut old_row, mut old_column, mut shown) = (0u32, 0u32, false);
    loop {
        let mut m = MouseState { x: 0, y: 0, buttons: 0, events: 0 };
        c::mouse_get(&mut m);
        let (mut row, mut column) = (0u32, 0u32);
        let inside = c::console_cell_at(m.x, m.y, &mut row, &mut column) != 0 && row < rows;
        let at = (row * columns + column) as usize;
        if inside && m.buttons & 1 != 0 {
            canvas[at] = b'#';
        }
        if inside && m.buttons & 2 != 0 {
            canvas[at] = b' ';
        }
        let mut cell = [0u8; 2];
        if shown {
            cell[0] = canvas[(old_row * columns + old_column) as usize];
            c::console_put(old_row, old_column, cell.as_ptr() as *const c_char, 0x0E);
        }
        if inside {
            cell[0] = canvas[at];
            c::console_put(row, column, cell.as_ptr() as *const c_char, 0x70);
            old_row = row;
            old_column = column;
        }
        shown = inside;
        let mut info = [0u8; c::MAX_COLUMNS + 1];
        let flag = |bit: u32, letter: &'static CStr| if m.buttons & bit != 0 { letter.as_ptr() } else { c"-".as_ptr() };
        c::ksnprintf(
            info.as_mut_ptr() as *mut c_char,
            info.len(),
            c" Mouse  x %3d  y %3d  %s %s %s  | left paints, right erases, a key quits ".as_ptr(),
            m.x,
            m.y,
            flag(1, c"L"),
            flag(4, c"M"),
            flag(2, c"R"),
        );
        c::console_put(rows, 0, info.as_ptr() as *const c_char, 0x1F);
        c::console_place_cursor(rows, columns - 1);
        if c::keyboard_getkey_or(mouse_moved) >= 0 || c::console_closing() != 0 {
            break;
        }
    }
    c::kfree(canvas.as_mut_ptr() as *mut c_void);
    c::console_clear();
}

unsafe fn cmd_color(args: Args) {
    match parse_number(arg(args, 1)) {
        Some(value) if args.len() > 1 && value <= 0xFF => c::console_set_color(value as u8),
        _ => usage(c"color"),
    }
}

unsafe fn cmd_heaptest(_: Args) {
    const COUNT: usize = 64;
    let mut blocks = [null_mut::<c_void>(); COUNT];
    let mut before = HeapStats { mapped_bytes: 0, used_bytes: 0, free_bytes: 0, blocks: 0 };
    let mut after = HeapStats { mapped_bytes: 0, used_bytes: 0, free_bytes: 0, blocks: 0 };
    c::heap_get_stats(&mut before);
    for round in 0..3 {
        for (i, block) in blocks.iter_mut().enumerate() {
            let size = 16 + (i * 37 + round * 101) % 2000;
            *block = c::kmalloc(size);
            if block.is_null() {
                return fail(c"heaptest", null(), c"allocation failed".as_ptr());
            }
            core::ptr::write_bytes(*block as *mut u8, i as u8, size);
        }
        for i in (0..COUNT).step_by(2).chain((1..COUNT).step_by(2)) {
            c::kfree(blocks[i]);
        }
    }
    c::heap_get_stats(&mut after);
    kprintf(c"heaptest: 192 allocations and frees OK; %u bytes in use before, %u after\n".as_ptr(), before.used_bytes, after.used_bytes);
}

unsafe fn cmd_crash(args: Args) {
    if arg(args, 1) == b"null" {
        kprintf(c"Reading address 0...\n".as_ptr());
        core::arch::asm!("mov {0}, dword ptr [0]", out(reg) _);
    } else {
        // the div instruction itself is what traps
        kprintf(c"Dividing by zero...\n".as_ptr());
        core::arch::asm!("xor edx, edx", "div {0:e}", in(reg) 0u32, inout("eax") 1u32 => _, out("edx") _);
    }
}

unsafe fn save_before_power_off() {
    crate::ai::ai_save(1);
    if c::store_available() != 0 && c::store_sync() == 0 {
        fail(c"disk", null(), c"could not save files before stopping".as_ptr());
    }
}

unsafe fn cmd_sync(_: Args) {
    if c::store_available() == 0 {
        return fail(c"sync", null(), c"no disk attached; files are kept in memory only".as_ptr());
    }
    crate::ai::ai_save(1);
    if c::store_sync() != 0 {
        kprintf(c"All files saved to disk.\n".as_ptr());
    } else {
        fail(c"sync", null(), c"write failed".as_ptr());
    }
}

unsafe fn cmd_df(_: Args) {
    let (files, dirs, bytes) = usage_totals();
    if c::store_available() == 0 {
        kprintf(c"No disk attached. In memory: %u files, %u bytes.\n".as_ptr(), files, bytes);
        return;
    }
    let mut info = StoreInfo { disk_bytes: 0, slot_bytes: 0, saved_bytes: 0, generation: 0, saved_ms_ago: 0, pending: 0 };
    c::store_get_info(&mut info);
    let used_percent = if info.slot_bytes != 0 { info.saved_bytes * 100 / info.slot_bytes } else { 0 };
    kprintf(c"Disk      %u KiB, room for %u KiB of files (two copies kept)\n".as_ptr(), info.disk_bytes / 1024, info.slot_bytes / 1024);
    kprintf(c"Saved     %u bytes (%u%% full), save #%u, %u s ago\n".as_ptr(), info.saved_bytes, used_percent, info.generation, info.saved_ms_ago / 1000);
    kprintf(c"Files     %u files in %u folders, %u bytes of content\n".as_ptr(), files, dirs - 1, bytes); // not / itself
    kprintf(c"Status    %s\n".as_ptr(), if info.pending != 0 { c"changes waiting to be saved".as_ptr() } else { c"everything saved".as_ptr() });
}

unsafe fn cmd_reboot(_: Args) -> () {
    save_before_power_off();
    kprintf(c"Rebooting...\n".as_ptr());
    core::arch::asm!("cli");
    while c::inb(0x64) & 2 != 0 {}
    c::outb(0x64, 0xFE); // pulse the CPU reset line through the keyboard controller
    loop {
        core::arch::asm!("hlt");
    }
}

unsafe fn cmd_shutdown(_: Args) -> () {
    save_before_power_off();
    kprintf(c"Shutting down...\n".as_ptr());
    core::arch::asm!("cli");
    c::outw(0x604, 0x2000); // QEMU ACPI power off
    c::outw(0xB004, 0x2000); // older QEMU and Bochs
    kprintf(c"It is now safe to turn off your computer.\n".as_ptr());
    loop {
        core::arch::asm!("hlt");
    }
}
