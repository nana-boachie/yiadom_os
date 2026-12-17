//! tree [path]: a folder and everything inside it, as a tree.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const FOLDER_COLOR: u8 = 0x09;
const NORMAL_COLOR: u8 = 0x07;

struct Totals {
    folders: i64,
    files: i64,
    bytes: i64,
}

fn walk(out: &mut Output, path: &str, indent: &mut [u8; 64], depth: usize, totals: &mut Totals) {
    let Ok(folder) = File::open(path, READ_ONLY) else { return };
    let mut entry = Entry::new();
    let mut next = Entry::new();
    let mut have = folder.next_entry(&mut entry);
    while have {
        // Look one ahead to know whether this is the last entry.
        let more = folder.next_entry(&mut next);
        let prefix = unsafe { core::str::from_utf8_unchecked(&indent[..depth * 4]) };
        out.str(prefix);
        out.str(if more { "|-- " } else { "`-- " });
        if entry.is_dir() {
            totals.folders += 1;
            out.color(FOLDER_COLOR);
            out.str(entry.name());
            out.str("/\n");
            out.color(NORMAL_COLOR);
            if depth < 15 {
                indent[depth * 4..depth * 4 + 4].copy_from_slice(if more { b"|   " } else { b"    " });
                let mut space = [0u8; 256];
                let child = join_path(path, entry.name(), &mut space);
                walk(out, child, indent, depth + 1, totals);
            }
        } else {
            totals.files += 1;
            totals.bytes += entry.size as i64;
            out.str(entry.name());
            out.str(" (");
            out.num(entry.size as i64);
            out.str(" bytes)\n");
        }
        core::mem::swap(&mut entry, &mut next);
        have = more;
    }
}

fn main(args: Args) -> i32 {
    let path = if args.len() > 1 { args.get(1) } else { "." };
    let info = match stat(path) {
        Ok(info) => info,
        Err(code) => {
            fail("tree", path, code);
            return 1;
        }
    };
    let mut out = Output::new();
    out.line(path);
    if !info.is_dir() {
        return 0;
    }
    let mut totals = Totals { folders: 0, files: 0, bytes: 0 };
    walk(&mut out, path, &mut [b' '; 64], 0, &mut totals);
    out.str("\n");
    out.num(totals.folders);
    out.str(" folders, ");
    out.num(totals.files);
    out.str(" files, ");
    out.num(totals.bytes);
    out.str(" bytes\n");
    0
}
