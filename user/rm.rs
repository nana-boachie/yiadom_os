//! rm [-r] path...: deletes files, or folders and their contents with -r.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const NOT_EMPTY: Error = 5;

fn main(args: Args) -> i32 {
    let recursive = args.get(1) == "-r";
    let first = if recursive { 2 } else { 1 };
    if args.len() <= first {
        eprint("usage: rm [-r] path...\n");
        return 2;
    }
    let mut status = 0;
    for i in first..args.len() {
        if let Err(code) = remove(args.get(i), recursive) {
            if code == NOT_EMPTY {
                eprint("rm: ");
                eprint(args.get(i));
                eprint(": folder is not empty (use rm -r)\n");
            } else {
                fail("rm", args.get(i), code);
            }
            status = 1;
        }
    }
    status
}
