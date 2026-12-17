//! wc [file...]: counts lines, words and bytes of files, or of what is
//! piped in (primes -l 100 | wc).
#![no_std]
#![no_main]

mod sys;
use sys::*;

#[derive(Default)]
struct Counts {
    lines: i64,
    words: i64,
    bytes: i64,
    in_word: bool,
}

impl Counts {
    fn add(&mut self, data: &[u8]) {
        for &c in data {
            if c == b'\n' {
                self.lines += 1;
            }
            let space = c == b' ' || c == b'\n' || c == b'\t';
            if !space && !self.in_word {
                self.words += 1;
            }
            self.in_word = !space;
        }
        self.bytes += data.len() as i64;
    }

    fn show(&self, out: &mut Output, name: &str) {
        out.num_right(self.lines, 6);
        out.str(" lines ");
        out.num_right(self.words, 6);
        out.str(" words ");
        out.num_right(self.bytes, 6);
        out.str(" bytes");
        if !name.is_empty() {
            out.str("  ");
            out.str(name);
        }
        out.str("\n");
    }
}

fn main(args: Args) -> i32 {
    let mut out = Output::new();
    let mut buffer = [0u8; 512];
    if args.len() < 2 {
        let mut counts = Counts::default();
        loop {
            let n = read_input(&mut buffer);
            if n == 0 {
                break;
            }
            counts.add(&buffer[..n]);
        }
        counts.show(&mut out, "");
        return 0;
    }
    let mut status = 0;
    for i in 1..args.len() {
        let name = args.get(i);
        let file = match File::open(name, READ_ONLY) {
            Ok(file) => file,
            Err(code) => {
                out.flush();
                fail("wc", name, code);
                status = 1;
                continue;
            }
        };
        let mut counts = Counts::default();
        loop {
            match file.read(&mut buffer) {
                Ok(0) => break,
                Ok(n) => counts.add(&buffer[..n]),
                Err(code) => {
                    out.flush();
                    fail("wc", name, code);
                    status = 1;
                    break;
                }
            }
        }
        counts.show(&mut out, name);
    }
    status
}
