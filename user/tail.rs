//! tail [-n lines]: the last lines of the input (10 unless -n says).
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let wanted = match option_num(&args, "-n") {
        None => 10,
        Some(Some(n)) if n >= 0 => n as usize,
        _ => {
            print("usage: tail [-n lines]\n");
            return 2;
        }
    };
    let Some(lines) = read_all_lines() else {
        print("tail: not enough memory\n");
        return 1;
    };
    let mut out = Output::new();
    for line in &lines[lines.len().saturating_sub(wanted)..] {
        out.line(line);
    }
    0
}
