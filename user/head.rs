//! head [-n lines]: the first lines of the input (10 unless -n says).
//! It stops as soon as it has them: the program feeding it stops too.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let wanted = match option_num(&args, "-n") {
        None => 10,
        Some(Some(n)) if n >= 0 => n,
        _ => {
            print("usage: head [-n lines]\n");
            return 2;
        }
    };
    let mut out = Output::new();
    let mut line = [0u8; 512];
    for _ in 0..wanted {
        match read_line(&mut line) {
            Some(next) => out.line(next),
            None => break,
        }
    }
    0
}
