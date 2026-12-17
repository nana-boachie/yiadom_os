//! mv from to: moves or renames a file or folder (into `to` if it is a folder).
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    if args.len() != 3 {
        eprint("usage: mv from to\n");
        return 2;
    }
    match rename(args.get(1), args.get(2)) {
        Ok(()) => 0,
        Err(code) => {
            fail("mv", args.get(1), code);
            1
        }
    }
}
