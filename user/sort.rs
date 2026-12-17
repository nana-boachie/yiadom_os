//! sort [-r] [-n]: the input lines in order. -n compares them as numbers,
//! -r reverses the order.
#![no_std]
#![no_main]

mod sys;
use sys::*;

/// The number a line starts with (0 if none), for -n.
fn leading_number(line: &str) -> i64 {
    let line = line.trim_start();
    let end = line
        .bytes()
        .enumerate()
        .position(|(i, b)| !(b.is_ascii_digit() || (i == 0 && b == b'-')))
        .unwrap_or(line.len());
    parse_int(&line[..end]).unwrap_or(0)
}

fn main(args: Args) -> i32 {
    let (reverse, numeric) = (has_flag(&args, "-r"), has_flag(&args, "-n"));
    let Some(lines) = read_all_lines() else {
        print("sort: not enough memory\n");
        return 1;
    };
    let before = |a: &str, b: &str| {
        let order = if numeric {
            leading_number(a).cmp(&leading_number(b)).then(a.cmp(b))
        } else {
            a.cmp(b)
        };
        (if reverse { order.reverse() } else { order }).is_lt()
    };
    // Shell sort: a few lines of code instead of the library's several KiB,
    // and quick enough for thousands of lines.
    let mut gap = 1;
    while gap < lines.len() / 3 {
        gap = gap * 3 + 1;
    }
    while gap > 0 {
        for i in gap..lines.len() {
            let mut j = i;
            while j >= gap && before(lines[j], lines[j - gap]) {
                lines.swap(j, j - gap);
                j -= gap;
            }
        }
        gap /= 3;
    }
    let mut out = Output::new();
    for line in lines.iter() {
        out.line(line);
    }
    0
}
