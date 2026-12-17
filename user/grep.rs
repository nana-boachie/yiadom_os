//! grep [-v] [-i] [-c] text: keeps the input lines that contain `text`.
//! -v keeps the others, -i ignores upper/lower case, -c only counts them.
//! Reads what is piped in (ls /bin | grep r) or a file (grep r < notes).
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn contains(line: &[u8], text: &[u8], any_case: bool) -> bool {
    if text.len() > line.len() {
        return false;
    }
    (0..=line.len() - text.len()).any(|i| {
        line[i..i + text.len()].iter().zip(text).all(|(a, b)| {
            if any_case { a.eq_ignore_ascii_case(b) } else { a == b }
        })
    })
}

fn main(args: Args) -> i32 {
    let mut text = None;
    for i in 1..args.len() {
        let word = args.get(i);
        if !word.starts_with('-') || word.len() == 1 {
            text = Some(word);
        }
    }
    let Some(text) = text else {
        print("usage: grep [-v] [-i] [-c] text   (input: a | grep text, or grep text < file)\n");
        return 2;
    };
    let (invert, any_case, count_only) = (has_flag(&args, "-v"), has_flag(&args, "-i"), has_flag(&args, "-c"));

    let mut out = Output::new();
    let mut line = [0u8; 512];
    let mut count = 0;
    while let Some(next) = read_line(&mut line) {
        if contains(next.as_bytes(), text.as_bytes(), any_case) != invert {
            count += 1;
            if !count_only {
                out.line(next);
            }
        }
    }
    if count_only {
        out.num(count);
        out.str("\n");
    }
    if count > 0 { 0 } else { 1 }
}
