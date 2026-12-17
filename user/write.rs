//! write file text...: replaces a file's contents with one line of text.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    if args.len() < 2 {
        eprint("usage: write file text...\n");
        return 2;
    }
    let name = args.get(1);
    let file = match File::open(name, WRITE_ONLY | CREATE | TRUNCATE) {
        Ok(file) => file,
        Err(code) => {
            fail("write", name, code);
            return 1;
        }
    };
    for i in 2..args.len() {
        let separator: &[u8] = if i > 2 { b" " } else { b"" };
        if let Err(code) = file.write(separator).and_then(|_| file.write(args.get(i).as_bytes())) {
            fail("write", name, code);
            return 1;
        }
    }
    if let Err(code) = file.write(b"\n") {
        fail("write", name, code);
        return 1;
    }
    0
}
