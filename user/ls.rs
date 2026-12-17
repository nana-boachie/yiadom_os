//! ls [path...]: lists folders (folders in blue) or shows files.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const FOLDER_COLOR: u8 = 0x09;
const NORMAL_COLOR: u8 = 0x07;

fn show(out: &mut Output, entry: &Entry) {
    if entry.is_dir() {
        out.color(FOLDER_COLOR);
        out.str("  ");
        out.str(entry.name());
        out.str("/\n");
        out.color(NORMAL_COLOR);
    } else {
        out.str("  ");
        out.str_left(entry.name(), 30);
        out.str(" ");
        out.num_right(entry.size as i64, 8);
        out.str(" bytes\n");
    }
}

fn list(out: &mut Output, path: &str, heading: bool) -> bool {
    let info = match stat(path) {
        Ok(info) => info,
        Err(code) => {
            out.flush();
            fail("ls", path, code);
            return false;
        }
    };
    if !info.is_dir() {
        show(out, &info);
        return true;
    }
    let folder = match File::open(path, READ_ONLY) {
        Ok(folder) => folder,
        Err(code) => {
            out.flush();
            fail("ls", path, code);
            return false;
        }
    };
    if heading {
        out.str(path);
        out.str(":\n");
    }
    let mut entry = Entry::new();
    let mut any = false;
    while folder.next_entry(&mut entry) {
        show(out, &entry);
        any = true;
    }
    if !any {
        out.str("  (empty)\n");
    }
    true
}

fn main(args: Args) -> i32 {
    let mut out = Output::new();
    if args.len() < 2 {
        return if list(&mut out, ".", false) { 0 } else { 1 };
    }
    let mut status = 0;
    for i in 1..args.len() {
        if !list(&mut out, args.get(i), args.len() > 2) {
            status = 1;
        }
    }
    status
}
