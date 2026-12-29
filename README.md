# Yiadom OS

A fresh C operating system for learning, starting with a tiny 32-bit x86 kernel.
Assembly sets up the stack; kernel behavior is C. Zig supplies the C compiler
and linker.

## Build and run on Windows

Requirements: PowerShell, Zig, QEMU for x86, and Rust for the programs in
`user/` with its 32-bit no-SSE target:

```powershell
rustup target add i586-unknown-linux-gnu
```

Without Rust the kernel still builds, just with an empty `/bin`.

To boot through GRUB, as a real PC would, the build also needs GRUB's image
tools in WSL (once):

```powershell
wsl -d archlinux -- sudo pacman -S --needed grub libisoburn mtools
```

(On Ubuntu or Debian: `sudo apt install grub-pc-bin grub-common xorriso mtools`.)

```powershell
.\run.ps1
```

This builds `build/yiadom.elf` and `build/yiadom.iso` (a bootable CD image,
about 700 KiB, made by `grub-mkrescue` in WSL) and boots the CD in QEMU. GRUB
shows a menu for 3 seconds:

- **Yiadom OS**: the normal boot, into the desktop.
- **Yiadom OS (text mode: no desktop)**: the 80 x 25 text screen with one
  shell, as before the desktop. GRUB passes `text` on the command line.
- **Yiadom OS (fresh start: ignore saved files)**: boots with empty files and
  doesn't read or change the disk, so your saved files are still there next
  time. GRUB passes `fresh` on the kernel's command line.
- **Reboot**.

`.\run.ps1 -Quick` skips GRUB and has QEMU load the kernel directly (faster,
and works without the GRUB tools; `run.ps1` also falls back to this when it
can't make the ISO). To compile without running, use `.\build.ps1`
(`-NoIso` skips the CD image). The menu is in `boot/grub.cfg`. Close QEMU to
stop.

Your files are saved to `yiadom-disk.img` (4 MiB, created on first run). Delete
it to start over with a fresh disk.

The default build is optimised for size: the kernel file is about 254 KiB,
of which 169 KiB are the programs it carries for `/bin` (vi alone is 55 KiB). `.\build.ps1 -Debug` builds without
optimisation and keeps symbols, which is easier to step through in a debugger.

GitHub builds the kernel on every push and pull request, then boots it in QEMU
twice, in text mode and into the desktop, and fails the check if it panics or
never reaches the shell prompt. The boot test reads what the kernel writes to
the serial port; to run it yourself in WSL (with `qemu-system-x86` installed),
use `bash .github/boot-test.sh build/yiadom.elf`.

## What it does now

Booting prints a checklist, then switches to a 1024 x 768 desktop of tiling
terminals, each running its own shell. A status bar along the top shows the
clock, uptime, task count, free memory and a button per terminal.

- **Desktop**: terminals tile themselves: the first fills the left half and
  the rest stack on the right. Keys (Alt is the desktop's key):

  | Keys | Does |
  | --- | --- |
  | Alt+Shift+Enter (or Alt+Enter) | Open a terminal (up to 8). QEMU's window on Windows catches plain Alt+Enter, so Shift helps it through |
  | Alt+Q, or `exit` | Close the focused terminal and stop everything started in it |
  | Alt+Tab, Alt+arrows, Alt+1..8, a click | Move the focus |
  | Alt+M | Make the focused terminal the main (left) one |
  | Alt+F | Show the focused terminal full screen, and back |
  | Alt+H | Show all these keys on screen (the top bar reminds you) |

  Each terminal has its own shell, folder, history, variables, jobs and
  Ctrl+C. Programs print to the terminal they were started in, even when it
  isn't focused. Alt+Tab may switch Windows apps instead unless QEMU has the
  keyboard (click into its window). With no graphics card that QEMU's
  `-vga std` provides, or with the text-mode menu entry, the OS stays on the
  80 x 25 text screen.
- **Graphics**: the Bochs/QEMU display adapter in 32-bit colour. The font is
  copied out of the VGA card's memory at boot (the one the BIOS loaded for
  text mode), so the kernel carries no font. Only the cells that changed are
  redrawn, and scrolling moves pixels instead of redrawing text.

- **CPU setup**: its own GDT and IDT. Every CPU exception stops the system
  with a panic screen naming the exception, the task, the registers and, for
  page faults, the faulting address.
- **Interrupts**: both PICs remapped to vectors 32-47; a 100 Hz PIT timer and
  a PS/2 keyboard driver (US layout, Shift, Caps Lock, Ctrl).
- **Memory**: a bitmap physical frame allocator built from the Multiboot
  memory map; paging with all RAM identity-mapped except page 0, so null
  pointers fault; a kernel heap (`kmalloc`, `kzalloc`, `kfree`) at
  `0xD0000000` that maps pages on demand and merges freed blocks.
- **Multitasking**: preemptive round-robin kernel tasks with 50 ms time
  slices, plus `task_yield`, `task_sleep`, blocking and `task_exit`. The
  keyboard blocks the shell until a key arrives, so an idle system halts the
  CPU instead of spinning.
- **Disk**: a polling ATA (IDE) driver. The whole file tree is saved to the
  disk image about a second after any change, and loaded at boot. The disk
  holds two copies; each save goes to the older one and only then becomes
  current, so a save cut off halfway (or a damaged copy, caught by checksum)
  falls back to the previous save. `sync` saves at once and `df` shows usage.
- **Programs (user space)**: programs run in ring 3, each in its own page
  directory, so they can't touch the kernel, the hardware or each other. A
  bad pointer, a privileged instruction or a divide by zero stops only that
  program, with a red message; Ctrl+C stops the one in the foreground (and
  any programs it started). They talk to the kernel through `int 0x80` (see
  below).
- **Background jobs**: `name args &` runs a program in the background as a
  numbered job. `jobs` lists them, `fg [n]` brings one to the front, and
  `kill %n` stops one. When a job ends the shell says so right away (`[1]
  Done  primes`), even while you are typing. A background program that asks
  for keyboard input pauses until you `fg` it. Programs can start other
  programs and wait for them (see `run`); if a parent ends first, its
  children become jobs of their own. Up to 7 programs run at once.
- **Pipes**: `a | b | c` (up to 6 commands) streams one program's output
  into the next through kernel pipes, 2 KiB each: a writer waits while the
  pipe is full, a reader while it is empty. When a reader quits early
  (`primes -l 9000000 | head -n 4`), the writer is stopped quietly. Built-ins
  can be part of a line too: `ls /bin | grep r`, `primes -l 100 | wc`.
  `< file` feeds a file to the first command. A whole line can run in the
  background as one job (`primes -l 100 | sort -r &`), as long as it has only
  programs. Typed input ends with Ctrl+D on an empty line.
- **Output**: `kprintf` and `ksnprintf`; everything on screen is mirrored to
  the COM1 serial port.
- **Shell**: a line editor (Left/Right, Home/End, Delete, Ctrl+A/E/U),
  Up/Down history, Tab completion for commands and file names, double
  quotes, `>` / `>>` to save any command's output to a file, `<` to read
  one, and `|` pipes. Output
  from background tasks never garbles the line you are typing.
- **Mouse**: a PS/2 mouse driver (IRQ 12). `mouse` tries it out: a
  highlighted cell follows the pointer, the left button paints and the right
  one erases. Programs read it with the mouse system call (see `clicks`).
- **Scripts**: `sh file [args]` runs a file of commands as if typed: `#`
  comment lines, `$1`..`$9` for its arguments (`$0` the script), `$?` for
  the last status, `exit [n]` to leave early; Ctrl+C stops it. `set name
  value` makes `$name` (`\$` for a plain `$`). `/etc/startup` runs at every
  boot; new disks get one with examples. A script's output can go to a file
  or a pipe like any command's (`sh build.sh > log.txt`).
- **Files**: an in-memory filesystem with `/home`, `/etc` and `/tmp`, saved
  to disk. The shell starts in `/home`. Programs open files and folders by
  handle (up to 32 each); a file that is open can't be deleted.
- **Clock**: the CMOS real-time clock drives `date` and the status bar.
- **vi**: a Rust program (`/bin/vi`) that works like the classic vi, for
  files up to 256 KB. On the desktop it opens its own window (mouse clicks
  move the cursor, dragging selects); in text mode it draws in its terminal.
  `:help` inside vi lists every key. It has:
  - any operator (`d c y < > g~ gu gU`) with any motion or count: `w b e ge
    W B E 0 ^ $ | f t F T ; , % { } ( ) H M L G gg n N * #`, `/` and `?`,
    marks; text objects `iw aw iW aW i" a" i' i( a( i{ a{ i[ i< ip ap`;
    `cw cc C s S x X D J gJ r R ~ Ctrl+A Ctrl+X`, and `.` to repeat;
  - visual mode: `v`, `V`, Ctrl+V blocks with `I` and `A` on every line;
  - registers `"a`-`"z` (`"A` appends), `"0`, `"_`; marks `ma 'a \`a`;
    macros `qa ... q @a @@`; undo `u U` and redo Ctrl+R, up to 400 KB of
    history; regex search with `\< \> \s \d \w [a-z] * \+ \=`;
  - ex commands with ranges (`%`, `.`, `$`, `'a`, `/pat/`, `+N`):
    `:s/old/new/gi` with `&`, `:g/pat/cmd`, `:v`, `:d :y :m :t :j :> :< :pu
    :k`, `:e :r :w :sav :x :wq :q!`, `:set nu wrap ic hls ai et ts= sw=`,
    `:reg`, `:marks`.
  Ctrl+C does not stop it; Alt+Q on its window saves first (to
  `/home/unsaved.txt` for a new file).
- **File browser**: `files [folder]` opens a window listing one folder,
  folders first, with each item's size and kind. Arrows, Page Up/Down and
  clicks move; Enter or a double-click opens: folders open in place, text
  files in vi, `.pnt` pictures in paint, and programs and `.sh` scripts in
  a new terminal. Space shows a preview (beside the list in a wide tile,
  below it in a narrow one). Typing filters the folder by name; Backspace
  and Esc edit or clear the search, and go up a folder when it is empty.
  Ctrl+N makes a file, Ctrl+D a folder, Ctrl+R renames, Delete deletes
  (it asks, and asks again before emptying a folder), Ctrl+C / Ctrl+X /
  Ctrl+V copy, cut and paste (folders with everything in them; a copy of
  `a.txt` in the same folder becomes `a-copy.txt`), Ctrl+S sorts by name
  or size, Ctrl+L reloads. A right-click opens a menu with the same
  actions. It notices changes made elsewhere within 2 seconds.

| Group | Commands |
| --- | --- |
| Files | `cd`, `pwd` (the file commands are programs, below) |
| Time | `date`, `uptime`, `calc <expression>`, `sleep <ms>` |
| System | `uname`, `cpu`, `mem`, `ps`, `spawn [counter\|spinner]`, `kill <id>`, `mouse`, `color <0xBF>`, `heaptest`, `crash [null]`, `reboot`, `shutdown` |
| Shell | `help [command]` (programs too), `clear`, `history`, `sh file [args]`, `set [name [value]]`, `exit [status]` |
| Programs | `jobs`, `fg [job]`, `kill %job`, plus every program in `/bin` |

Examples:

```text
echo "hello   world" > note.txt
ls /etc >> note.txt
mkdir -p projects/os
cp note.txt projects/os
calc (0xFF + 1) * 3
primes 9000000 > big.txt &
guess &
fg 2
primes -l 100 | tail -n 3
ls /bin | grep -v r | upper
sort < names.txt | uniq -c | sort -n -r | head -n 5 > top.txt
```

To see the serial log in the terminal, run QEMU yourself with
`-serial stdio`:

```powershell
& 'C:\Program Files\qemu\qemu-system-i386.exe' -m 32M -serial stdio -kernel build\yiadom.elf
```

Size notes: the release build uses `-Os`, puts each function in its own
section so `--gc-sections` drops unused code, discards unwind tables and
symbols, and packs sections without page padding (`-n` and `linker.ld`). The
page allocator's bitmap is placed after the kernel and sized to the RAM
present (1 KiB for 32 MiB) instead of a fixed 96 KiB array.

Build note: `build.ps1` passes `-mcpu=i686`. Without it the compiler may copy
64-bit values through SSE registers even with `-mno-sse`, and the kernel never
enables SSE, so those instructions fault as "Invalid opcode".

### Programs

Programs are written in Rust in `user/`. `build.ps1` compiles each
`user/<name>.rs` (with `-C opt-level=z`, LTO and `panic=abort`, no standard
library), links it at `0x40000000`, and embeds it in the kernel, which copies
it to `/bin/<name>` at boot. Type its name in the shell to run it:

| Program | What it shows |
| --- | --- |
| `hello [args]` | Ring 3 works: prints its process ID and arguments |
| `guess` | Reading typed input: a number-guessing game |
| `primes [-l] [limit]` | A CPU-bound program; the timer still preempts it. `-l` lists every prime |
| `crashme null\|kernel\|port\|halt\|divide\|stack\|pointer` | Each kind of fault stops only the program |
| `run [-C folder] [-p] prog args , prog args ...` | Starting programs from a program (spawn and wait); `-p` runs them at the same time, `-C` in another folder |
| `grep [-v] [-i] [-c] text` | Lines containing `text`; `-v` the others, `-i` any case, `-c` just count |
| `head [-n N]`, `tail [-n N]` | The first or last N lines (10 by default) |
| `sort [-r] [-n]` | Lines in order; `-n` by number, `-r` reversed |
| `uniq [-c]` | Drops repeated lines; `-c` counts them |
| `upper` | Capital letters |
| `ls [path...]`, `tree [path]` | Folder listings, read entry by entry through a folder handle |
| `cat [file...]`, `wc [file...]` | Files by handle, or the input when given no file |
| `cp`, `mv`, `rm [-r]`, `mkdir [-p]`, `touch`, `write file text` | Changing files and folders |
| `echo text...` | Prints its arguments |
| `vi [file]` | The text editor (above), in a window or its terminal |
| `files [folder]` | A file browser window (below) |
| `cal [month year]` | A calendar from the real-time clock, today highlighted |
| `find [folder] [text]` | Every path below a folder whose name contains `text` |
| `clicks [n]` | Waits for mouse clicks and says where they were |
| `clock` | A window with an analogue clock and the date |
| `paint [file]` | A window to draw in: click a colour, left paints, right erases; `s` saves (default `/home/picture.pnt`), `c` clears, `q` or Alt+Q saves and quits |
| `snake` | An original snake-style game in a window: arrows or WASD, `p` pauses, Space plays again |
| `net` | The network card and the address DHCP gave this computer |
| `host name...` | Looks names up through DNS |
| `ping host [count]` | Echo requests, with the round trip of each |
| `fetch http://host[:port]/path [file]` | Downloads a page over HTTP (follows redirects) to the screen, a pipe or a file |
| `ai [learn ...\| say ...\| forget]` | The tiny AI: what it knows; learn from files, piped text or `http://` pages; write text in that style; start over |

#### Windows

On the desktop a program can open a window: a tile of its own that it draws
in, placed like a terminal (Alt+Q, Alt+M, Alt+F and clicks work on it). Start
it with `&` to keep using the terminal. In Rust:

```rust
let mut w = Window::open().unwrap();      // None in text mode or with 8 tiles open
loop {
    match w.wait() {                        // or w.event(ms): None when the time is up
        Event::Redraw(width, height) => {   // new, moved or resized: draw everything
            w.fill(0, 0, width, height, 0x16191E);
            w.text(10, 10, "hello", 0xFFFFFF, 0x16191E);
            w.line(0, 40, width, 40, 0x6FA8F5);
        }
        Event::Key(k) => { /* letters, or KEY_UP .. KEY_RIGHT; 3 is Ctrl+C */ }
        Event::MouseDown(x, y, buttons) | Event::MouseMove(x, y, buttons) => {}
        Event::Close => return 0,           // Alt+Q: stopped anyway after 3 s
        _ => {}
    }
}
```

Drawing is batched (64 shapes a system call) and clipped to the window; the
kernel's font does the text, so programs carry none. The window closes when
the program ends. Nothing is kept for a window: when it moves or another tile
covers it, the program gets `Redraw` and draws again, which keeps memory use
tiny (`clock` is 4.6 KB, `paint` 3.8 KB).

Each program's first `//!` line is its help: `help ls` shows it.

The filters read what is piped in, a file sent with `<`, or what you type
(end it with Ctrl+D).

To add one, create `user/myprog.rs`:

```rust
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    print("Hi, ");
    print(args.get(1));
    print("!\n");
    0 // exit code
}
```

`user/sys.rs` is the runtime: `print`, `print_num`, `eprint` (to the
screen even inside a pipe), `Output` (buffered output, much faster into a
pipe), `read_line` (None at the end of input), `read_input`,
`read_all_lines`, `get_key`, `sleep`, `time_ms`, `pid`, `alloc`,
`File` (`open` with `READ_ONLY`, `WRITE_ONLY`, `CREATE`, `TRUNCATE`,
`APPEND`; `read`, `write`, `seek`, `next_entry` for folders; closed when
dropped), `stat`, `make_dir`, `remove`, `rename`, `error_text`, `fail`,
`set_color`, `date`, `change_dir`, `current_dir`, `mouse`, `mouse_wait`, `Window` and
`Event` (see Windows above), `num_text`, `read_file`, `write_file`, `append_file`, `spawn`, `wait`,
`parse_int`, `has_flag`, `option_num`, `join_path`, `base_name` and `exit`. It avoids `core::fmt` to keep
programs to a few KiB.

System calls (`int 0x80`; eax = number, ebx/ecx/edx = arguments, result in
eax, -1 on error):

| eax | Call | Arguments |
| --- | --- | --- |
| 0 | exit | code |
| 1 | write | buffer, length; into the pipe if there is one |
| 2 | read_line | buffer, capacity; returns the length, -1 at the end of input |
| 3 | get_key | (blocks until a key; the next byte from a pipe) |
| 4 | sleep | milliseconds |
| 5 | time | milliseconds since boot |
| 6 | getpid | |
| 7 | sbrk | bytes; returns the old end of the program's memory |
| 8 | read_file | path, buffer, capacity; returns the file size |
| 9, 10 | write_file, append_file | path, buffer, length |
| 11 | spawn | command line, length, detached; returns the new process id. A detached program runs on its own: nobody waits for it, Ctrl+C in the terminal doesn't stop it, and its slot frees itself when it ends |
| 12 | wait | process id of a child; returns its exit code |
| 13 | open | path, flags (1 read, 2 write, 4 create, 8 truncate, 16 append); returns a handle |
| 14 | close | handle |
| 15 | read | handle, buffer, capacity; 0 at the end. Handle 0 is the input |
| 16 | write_to | handle, buffer, length. 1 is the output, 2 the screen |
| 17 | seek | handle, offset, from (0 start, 1 here, 2 end); returns the position |
| 18 | stat | path, entry (size, is_dir, name[32]) |
| 19 | read_dir | folder handle, entry; 1 per entry, 0 after the last |
| 20, 21, 22 | make_dir, remove, rename | path; path, recursive; from, to |
| 23 | color | text color, when the output is the screen |
| 24 | date | buffer for year, month, day, hour, minute, second, weekday |
| 25 | change_dir | path: the program's own folder (programs it starts begin there) |
| 26 | current_dir | buffer, capacity; returns the path's length |
| 27 | mouse | last events count, wait (1 = until it changes), buffer for x, y, buttons, events |
| 28 | window_open | opens this program's window; -1 in text mode or with no free tile |
| 29 | window_draw | records, count: each 40 bytes (op 1 fill, 2 line, 3 text; x, y, w, h, colour, background, text, length) |
| 30 | window_event | timeout in ms (0xFFFFFFFF: forever), -, buffer for type, key, x, y, buttons; 1, or 0 on timeout |
| 31 | window_close | closes the window (also done when the program ends) |
| 32 | net_info | buffer for address, mask, router, DNS, hardware address, card found, configured |
| 33 | resolve | name, length, buffer for the address; -1 no such name, -2 no answer |
| 34 | ping | address, sequence number, timeout ms; the round trip in ms or -1 |
| 35 | tcp_connect | address, port; a connection 1-8, or -1 refused, -2 timed out, -3 no network, -4 full |
| 36 | tcp_send | connection, data, length; waits until it is all queued |
| 37 | tcp_receive | connection, buffer, capacity; waits for data, 0 once the other side has closed |
| 38 | tcp_close | connection (also done when the program ends) |
| 39 | ai_learn | text, length: teaches the tiny AI |
| 40 | ai_say | buffer holding a start (may be empty), capacity: writes a continuation after it; the total length |
| 41 | ai_stats | buffer for characters learned, commands learned, slots used, slots |
| 42 | ai_forget | clears what it learned |
| 43 | screen | for full-screen programs in a terminal; low byte of the first value: 0 size (columns << 16 \| rows), 1 put cells (count in the upper bits; row << 16 \| column; cells), 2 cursor (row, column), 3 clear, 4 raw keys on/off (Ctrl+C then arrives as key 3) |
| 44 | terminal | command line, length: opens a new desktop terminal whose shell runs it; -1 with no desktop or no room |

File calls return a negative error code on failure (1 not found, 2 already
exists, 3 not a folder, 4 is a folder, 5 not empty, 6 bad name, 7 out of
memory, 8 in use, 9 into itself, 10 open in a program, 11 too many open).

Output saved with `>` is collected while the program runs and written to the
file when it ends (programs it starts write to the same place). Programs
also share their pipes with the programs they start.

Memory layout: the kernel's 1:1 map of RAM below 1 GiB and its heap at
`0xD0000000` appear in every address space but only ring 0 may use them.
Programs get 1-3 GiB: code from `0x40000000`, memory from `sbrk` after it,
and a 32 KiB stack ending at `0xC0000000`.

### Networking

`run.ps1` gives QEMU an Intel e1000 card on its built-in "user" network,
which works like a home router: it hands out an address by DHCP (10.0.2.15),
answers DNS at 10.0.2.3, and passes connections on to the internet through
Windows. 10.0.2.2 is the Windows PC itself, so `fetch http://10.0.2.2:8000/`
reaches a web server running on it.

The stack is written in Rust and kept small (about 13 KiB): a kernel task
called `net` checks the card every 10 ms, so there are no interrupt handlers;
packets are built straight in the card's buffers. TCP keeps sent data until
it is acknowledged, sends it again after 1, 2, 4, 8 s, advertises its free
receive space so a fast server can't overrun a slow program, and closes
properly. Not there yet: being a server (accepting connections), UDP for
programs, and https, which needs TLS encryption.

QEMU's user network can't pass pings to the internet from Windows, and it
never says "refused" for a closed port on the PC (`fetch` gives up after
about 15 s); `ping 10.0.2.2` works.

### The tiny AI

Yiadom has a small AI built in that learns as you use it, online or
offline. It is a character model, not a big neural network (those need
gigabytes; this needs 64 KiB): for the last 1, 2, 3, 5 and 8 characters it
has seen, it counts which character came next, and predicts from the
longest of those it recognises. When its table is full, the least-used
entries give way, so it keeps what it sees often.

- **Commands:** it learns every command you type. As you type, it shows
  its guess for the rest of the line in grey (on an empty line, a guess at
  your next command); Right arrow takes it. It only shows a guess it has
  seen at least twice.
- **Text:** `ai learn notes.txt`, `cat notes.txt | ai learn`, or, when
  online, `ai learn http://...` (it strips the HTML), then
  `ai say Once upon a` writes on in the same style. Offline it writes
  from what it already knows.
- What it learns is saved in `/etc/ai.model` (after 10 changes or 30 s,
  and on `sync` and `shutdown`), so it keeps learning across boots.
  `ai forget` starts it over.

### Rust in the kernel

The kernel is moving from C to Rust one module at a time. `src/rust` is one
crate (`#![no_std]`) that `build.ps1` compiles into a static library and
links in with the C files. Each module exports exactly the functions its C
header declares (`#[no_mangle] extern "C"`), so the C code calling it
doesn't change, and every step can be booted and tested on its own.

| Rust module | Was | Does |
| --- | --- | --- |
| `rust/calc.rs` | `calc.c` | The `calc` expression parser |
| `rust/pipe.rs` | `pipe.c` | Pipe buffers: blocking reads and writes, end of input |
| `rust/fs.rs` | `fs.c` | The filesystem tree: paths, create, remove, move, copy, reading and writing at an offset, and saving it as one block. Its nodes keep the C `struct fs_node` layout, since C code walks the tree |
| `rust/shell.rs` | `shell.c` | The shell: line editor, history, Tab completion, the AI's guesses, `$` variables, quotes, `\|` `<` `>` `>>` `&`, and `sh` scripts. Each terminal's shell keeps its state in its terminal |
| `rust/commands.rs` | `commands.c` | Every built-in command and the status bar task. Output goes through the C `kprintf`, so the wording is unchanged |
| `rust/console.rs` | `console.c` | Terminals: cells, cursor, colours, scrolling, output capture for `>`, the status bar. `Terminal` keeps the C `struct terminal` layout, since the keyboard and process code use its fields; `console.h` checks the two match |
| `rust/desktop.rs` | `desktop.c` | The tiling desktop: layout, drawing only what changed, the status bar buttons, the pointer, the Alt+H panel, Alt keys and clicks, and program windows with their events |
| `rust/gfx.rs` | `gfx.c` | Graphics mode on the Bochs/QEMU adapter, the font copied from the VGA card, and the drawing the desktop uses |
| `rust/serial.rs` | `serial.c` | The COM1 serial port that mirrors console output |
| `rust/pic.rs` | `pic.c` | The two 8259 interrupt controllers: remapping, masks, end of interrupt, spurious IRQs |
| `rust/rtc.rs` | `rtc.c` | The CMOS real-time clock and the day of the week |
| `rust/timer.rs` | `timer.c` | The PIT timer: 100 ticks a second, each one a chance for the scheduler to switch tasks |
| `rust/kstring.rs` | `kstring.c` | `memset`, `memcpy`, `strcmp` and friends. The copies and fills are single `rep` instructions, so the compiler can't turn them into calls to themselves |
| `rust/cpu.rs` | `cpu.c` | The processor's name and features, from CPUID |
| `rust/gdt.rs` | `gdt.c` | The segment table and the task state segment that gives the CPU a kernel stack when a program is interrupted |
| `rust/ata.rs` | `ata.c` | The IDE disk driver (polled reads and writes) |
| `rust/pmm.rs` | `pmm.c` | Physical memory: a bitmap of 4 KiB frames, built from the bootloader's memory map |
| `rust/paging.rs` | `paging.c` | Page tables: the kernel's 1:1 map of RAM, and a directory per program that shares the kernel's part |
| `rust/heap.rs` | `heap.c` | The kernel heap: `kmalloc`, `kzalloc`, `kfree` |
| `rust/e1000.rs` | (new) | The Intel e1000 network card driver |
| `rust/net.rs` | (new) | Ethernet, ARP, IPv4, ICMP, UDP, DHCP and DNS, and the calls for programs |
| `rust/tcp.rs` | (new) | TCP connections (the client side) |
| `rust/ai.rs` | (new) | The tiny AI: a learning character model, saved to `/etc/ai.model` |
| `rust/c.rs` | | The C functions and structs Rust uses (heap, tasks, processes, `kprintf`) and `NoInterrupts` |

Code that sleeps while other tasks change the same data (like a pipe) works
through raw pointers instead of `&mut`, which would let the compiler assume
nothing else changes it. A Rust panic shows the usual panic screen; it
doesn't format a message, since `core::fmt` alone would add ~15 KB. The
nineteen moved modules cost about 4 KiB more than the C they replaced, most
of it Rust's bounds checks.

### Source map

| File | Purpose |
| --- | --- |
| `boot.S`, `linker.ld` | Multiboot entry, boot stack, memory layout |
| `boot/grub.cfg` (top folder) | The GRUB menu |
| `idt.c`, `isr.S` | Interrupt table, entry stubs, panics (the segments are `rust/gdt.rs`) |
| `keyboard.c`, `mouse.c` | Keyboard and mouse drivers (the interrupt controller and timer are `rust/pic.rs` and `rust/timer.rs`) |
| `task.c` | Tasks and the scheduler |
| `kprintf.c` | Formatted text output (the serial mirror is `rust/serial.rs`, the terminals `rust/console.rs`) |
| `store.c` | Two-copy saves with checksums, autosave (the disk driver is `rust/ata.rs`) |
| `rust/` | The parts of the kernel already moved to Rust (see below) |
| `process.c` | Program loading (ELF), the process table, jobs, system calls, program faults |
| `user/sys.rs`, `user/mem.S` | Runtime for Rust programs |
| `user/*.rs` | The programs in `/bin` |
| `kernel.c` | Boot sequence |

## Early lessons

These describe the first versions of the kernel; the code has since grown
past them.

### Lesson 1: boot and print

`src/boot.S` supplies the Multiboot header, disables interrupts, reserves a
16 KiB stack, and calls `kernel_main` with the bootloader magic value.
`linker.ld` places the kernel at 1 MiB.

`src/console.c` (now `src/rust/console.rs`) writes to VGA text memory at `0xB8000`. Each cell contains a
character byte and a color byte. `row * 80 + column` locates a cell. `volatile`
preserves hardware writes. The CPU halts with interrupts disabled afterward.
There is no standard library or host OS underneath this kernel.

Try changing the greeting and its color (`0x0A` green, `0x0B` cyan).
Rebuild after each change. Explain why the color is shifted left by eight bits.

### Lesson 2: a text console

`console_write` prints at a saved row and column. `\n` starts a new line;
`\r` returns to the start of the current line. After column 79, text wraps.
At the bottom of the screen, the console moves rows 1 through 24 upward,
clears the last row, and continues there. Existing characters retain their colors;
`console_set_color` affects subsequent output and cleared cells.

The cursor is a position stored in C variables; there is no visible hardware
cursor yet. Output is ASCII, without tab expansion or Unicode support.

Experiments (Lesson 3 replaced the demo loop in `src/kernel.c`; add a loop
back to try these):

- Change the loop count from 5 to 30 and observe which lines scroll away.
- Print a string longer than 80 characters to check wrapping.
- Print `"First\rNext"` and predict which characters remain.
- Explain why scrolling copies from top to bottom and clears the final row.

### Lesson 3: CPU setup with a GDT and an IDT

Until now the kernel ran on tables the bootloader left behind. This lesson
installs the kernel's own.

**Global descriptor table.** `src/gdt.c` builds three 8-byte segment
descriptors: the required null entry, ring 0 code, and ring 0 data. Both real
segments use base 0 and a 4 GiB limit, a "flat" model where segmentation stays
out of the way and paging will handle protection later. A selector is the
entry's byte offset in the table, so code is `0x08` and data is `0x10`.

`lgdt` only tells the CPU where the table is. Each segment register caches its
old descriptor until it is reloaded, so `gdt_init` far-jumps to reload `CS`,
then moves `0x10` into `DS`, `ES`, `FS`, `GS`, and `SS`. QEMU's Multiboot
loader also uses `0x08` for code, so the printed value does not change; the
difference is that the descriptor now comes from our table.

**Interrupt descriptor table.** `src/idt.c` fills vectors 0 to 31, the CPU
exceptions, with 32-bit interrupt gates (`0x8E`: present, ring 0, interrupts
off while the handler runs). Vectors 32 to 255 stay empty until hardware
interrupts arrive in Lesson 5.

`src/isr.S` has one small stub per exception. Some exceptions push an error
code and some do not, so stubs without one push a zero. Every stub then pushes
its vector number and jumps to `isr_common`, which saves all registers with
`pusha` and calls `isr_handler` in C with a pointer to that saved
`struct interrupt_frame`. On return it restores the registers and uses `iret`.

The kernel tests the table with `int3`. A breakpoint is a *trap*: the saved
`eip` already points past the instruction, so the handler returns and
`kernel_main` continues. Other exceptions are *faults* that would repeat
forever if the handler returned, so for now it prints the vector and halts.
Interrupts are still disabled; `int3` works because software interrupts ignore
the interrupt flag.

`console_write_dec` and `console_write_hex` print numbers. Array initializers
such as `char text[11] = "0x"` are avoided because the compiler may turn them
into calls to `memset`, which this kernel does not have.

Experiments:

- Uncomment the division by zero in `src/kernel.c`. Predict the vector number
  before booting.
- Replace `int3` with `__asm__ volatile ("int $4")`. Why does the kernel halt
  instead of returning?
- Remove the far jump from `gdt_init`. Does it still boot? Why is that luck
  rather than correctness?
- Change the code descriptor's access byte from `0x9A` to `0x92` (data instead
  of code). Explain what happens at the far jump.
- Compare the return address printed for `int3` with `build/yiadom.elf` using
  `zig objdump -d build/yiadom.elf`.

## Roadmap

Done: console, GDT and IDT, exception reports, timer and keyboard interrupts,
physical memory, paging, kernel heap, preemptive kernel tasks, an in-memory
filesystem saved to disk, the real-time clock, an interactive shell, vi,
Rust programs running in ring 3 with system calls, background jobs with
programs that start other programs, pipes, booting through GRUB, and file
handles (`ls`, `cat` and the other file tools are programs), scripts, and
date and folder calls for programs, a PS/2 mouse, and a tiling desktop of
terminals in graphics mode, windows that Rust programs draw in, and
networking (DHCP, DNS, ping, TCP and an HTTP client) and a tiny learning AI,
both written in Rust.

Next:

1. Boot on real hardware from a USB stick (the same GRUB image, written to
   the stick). Real graphics cards have no Bochs adapter, so the desktop
   would need GRUB to set the screen mode and a font of its own; until then
   real hardware gets text mode.
