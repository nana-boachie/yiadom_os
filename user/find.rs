//! find [folder] [text]: lists every path under a folder (default: here)
//! whose name contains `text`, e.g. find / .txt
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn walk(out: &mut Output, folder: &str, text: &str, depth: u32, found: &mut i64) {
    let Ok(handle) = File::open(folder, READ_ONLY) else { return };
    let mut entry = Entry::new();
    while handle.next_entry(&mut entry) {
        let mut space = [0u8; 256];
        let path = join_path(folder, entry.name(), &mut space);
        if entry.name().contains(text) {
            out.str(path);
            out.str(if entry.is_dir() { "/\n" } else { "\n" });
            *found += 1;
        }
        if entry.is_dir() && depth < 16 {
            walk(out, path, text, depth + 1, found);
        }
    }
}

fn main(args: Args) -> i32 {
    let mut space = [0u8; 256];
    let here = current_dir(&mut space);
    let folder = if args.len() > 1 { args.get(1) } else { here };
    let text = if args.len() > 2 { args.get(2) } else { "" };
    match stat(folder) {
        Ok(info) if info.is_dir() => {}
        Ok(_) => {
            fail("find", folder, 3);
            return 1;
        }
        Err(code) => {
            fail("find", folder, code);
            return 1;
        }
    }
    let mut found = 0;
    let mut out = Output::new();
    walk(&mut out, folder, text, 0, &mut found);
    if found == 0 { 1 } else { 0 }
}
