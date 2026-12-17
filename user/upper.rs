//! upper: the input in capital letters. echo hello | upper
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(_: Args) -> i32 {
    let mut out = Output::new();
    let mut line = [0u8; 512];
    while let Some(next) = read_line(&mut line) {
        let length = next.len();
        line[..length].make_ascii_uppercase();
        out.bytes(&line[..length]);
        out.str("\n");
    }
    0
}
