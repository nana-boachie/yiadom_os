//! uniq [-c]: drops a line when it repeats the one before (sort first to
//! drop all repeats). -c puts how many times each line came first.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn show(out: &mut Output, line: &[u8], times: i64, counts: bool) {
    if counts {
        out.num(times);
        out.str(" ");
    }
    out.bytes(line);
    out.str("\n");
}

fn main(args: Args) -> i32 {
    let counts = has_flag(&args, "-c");
    let mut out = Output::new();
    let mut previous = [0u8; 512];
    let mut previous_length = 0;
    let mut times = 0;
    let mut line = [0u8; 512];
    while let Some(next) = read_line(&mut line) {
        let next = next.as_bytes();
        if times > 0 && next == &previous[..previous_length] {
            times += 1;
            continue;
        }
        if times > 0 {
            show(&mut out, &previous[..previous_length], times, counts);
        }
        previous[..next.len()].copy_from_slice(next);
        previous_length = next.len();
        times = 1;
    }
    if times > 0 {
        show(&mut out, &previous[..previous_length], times, counts);
    }
    0
}
