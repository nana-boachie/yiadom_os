//! echo text...: prints its arguments. echo "two  spaces" > note.txt
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let mut out = Output::new();
    print_args(&mut out, &args, 1);
    out.str("\n");
    0
}
