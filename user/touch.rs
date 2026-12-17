//! touch file...: creates empty files if they don't exist yet.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    if args.len() < 2 {
        eprint("usage: touch file...\n");
        return 2;
    }
    let mut status = 0;
    for i in 1..args.len() {
        let path = args.get(i);
        if stat(path).is_ok() {
            continue;
        }
        if let Err(code) = File::open(path, WRITE_ONLY | CREATE) {
            fail("touch", path, code);
            status = 1;
        }
    }
    status
}
