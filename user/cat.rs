//! cat [file...]: prints files, or what is piped in (ls | cat).
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let mut buffer = [0u8; 512];
    if args.len() < 2 {
        loop {
            let n = read_input(&mut buffer);
            if n == 0 {
                return 0;
            }
            print_bytes(&buffer[..n]);
        }
    }
    let mut status = 0;
    for i in 1..args.len() {
        let name = args.get(i);
        let file = match File::open(name, READ_ONLY) {
            Ok(file) => file,
            Err(code) => {
                fail("cat", name, code);
                status = 1;
                continue;
            }
        };
        let mut last = b'\n';
        loop {
            match file.read(&mut buffer) {
                Ok(0) => break,
                Ok(n) => {
                    print_bytes(&buffer[..n]);
                    last = buffer[n - 1];
                }
                Err(code) => {
                    fail("cat", name, code);
                    status = 1;
                    break;
                }
            }
        }
        if last != b'\n' {
            print("\n");
        }
    }
    status
}
