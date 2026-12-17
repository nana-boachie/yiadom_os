//! cp from to: copies a file (into `to` if it is a folder).
#![no_std]
#![no_main]

mod sys;
use sys::*;

const EXISTS: Error = 2;
const IS_DIR: Error = 4;

fn copy(from: &str, to: &str) -> Result<(), (Error, bool)> {
    // The error's flag says whether it is about `to` rather than `from`.
    let source = stat(from).map_err(|e| (e, false))?;
    if source.is_dir() {
        return Err((IS_DIR, false));
    }
    let mut space = [0u8; 256];
    let target = match stat(to) {
        Ok(info) if info.is_dir() => join_path(to, base_name(from), &mut space),
        Ok(_) => return Err((EXISTS, true)),
        Err(_) => to,
    };
    if stat(target).is_ok() {
        return Err((EXISTS, true));
    }
    let input = File::open(from, READ_ONLY).map_err(|e| (e, false))?;
    let output = File::open(target, WRITE_ONLY | CREATE | TRUNCATE).map_err(|e| (e, true))?;
    let mut buffer = [0u8; 512];
    loop {
        let n = input.read(&mut buffer).map_err(|e| (e, false))?;
        if n == 0 {
            return Ok(());
        }
        output.write(&buffer[..n]).map_err(|e| (e, true))?;
    }
}

fn main(args: Args) -> i32 {
    if args.len() != 3 {
        eprint("usage: cp from to\n");
        return 2;
    }
    match copy(args.get(1), args.get(2)) {
        Ok(()) => 0,
        Err((code, about_target)) => {
            fail("cp", if about_target { args.get(2) } else { args.get(1) }, code);
            1
        }
    }
}
