//! mkdir [-p] path...: creates folders; -p also creates missing parents
//! and doesn't mind folders that already exist.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const NOT_DIR: Error = 3;

fn make_parents(path: &str) -> Result<(), Error> {
    for (i, c) in path.char_indices().chain(core::iter::once((path.len(), '/'))) {
        if c != '/' || i == 0 {
            continue;
        }
        let partial = &path[..i];
        match stat(partial) {
            Ok(info) if info.is_dir() => continue,
            Ok(_) => return Err(NOT_DIR),
            Err(_) => make_dir(partial)?,
        }
    }
    Ok(())
}

fn main(args: Args) -> i32 {
    let parents = args.get(1) == "-p";
    let first = if parents { 2 } else { 1 };
    if args.len() <= first {
        eprint("usage: mkdir [-p] path...\n");
        return 2;
    }
    let mut status = 0;
    for i in first..args.len() {
        let path = args.get(i);
        let result = if parents { make_parents(path) } else { make_dir(path) };
        if let Err(code) = result {
            fail("mkdir", path, code);
            status = 1;
        }
    }
    status
}
