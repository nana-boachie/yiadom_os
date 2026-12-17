//! clicks [n]: prints where the mouse is each time a button goes down
//! (n clicks, 3 by default) - the mouse system call from a program.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let wanted = if args.len() > 1 { parse_int(args.get(1)).unwrap_or(3) } else { 3 };
    let Some(mut last) = mouse() else {
        eprint("clicks: no mouse\n");
        return 1;
    };
    print("Click anywhere (Ctrl+C to stop).\n");
    let mut clicks = 0;
    while clicks < wanted {
        let Some(now) = mouse_wait(&last) else { return 1 };
        let pressed = now.buttons & !last.buttons;
        if pressed != 0 {
            clicks += 1;
            let mut out = Output::new();
            out.str(match pressed {
                1 => "left",
                2 => "right",
                4 => "middle",
                _ => "buttons",
            });
            out.str(" click at column ");
            out.num((now.x / 8) as i64);
            out.str(", row ");
            out.num((now.y / 16) as i64);
            out.str("\n");
        }
        last = now;
    }
    0
}
