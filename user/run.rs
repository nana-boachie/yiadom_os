//! run: starts other programs and waits for them (the spawn and wait calls).
//!   run hello a , primes 1000          one after another
//!   run -p primes 9000000 , primes 9000000   at the same time
//!   run -C /etc ls , cat motd           in another folder (change_dir)
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn report(command: &str, code: i32) {
    print("[run] '");
    print(command);
    print("' ended with ");
    print_num(code as i64);
    print("\n");
}

fn main(args: Args) -> i32 {
    let mut first = 1;
    if args.get(first) == "-C" {
        if let Err(code) = change_dir(args.get(first + 1)) {
            fail("run", args.get(first + 1), code);
            return 1;
        }
        first += 2; // the programs it starts begin in that folder too
    }
    let parallel = args.get(first) == "-p";
    if parallel {
        first += 1;
    }
    if args.len() <= first {
        print("usage: run [-C folder] [-p] program args [, program args ...]\n");
        print("  Runs each program in turn; -p runs them all at the same time.\n");
        return 1;
    }

    // The shell split the line into words; join them again, then split on commas.
    let mut line = [0u8; 256];
    let mut n = 0;
    for i in first..args.len() {
        let word = args.get(i).as_bytes();
        if n + word.len() + 1 > line.len() {
            print("run: command line too long\n");
            return 1;
        }
        if n > 0 {
            line[n] = b' ';
            n += 1;
        }
        line[n..n + word.len()].copy_from_slice(word);
        n += word.len();
    }
    let text = unsafe { core::str::from_utf8_unchecked(&line[..n]) };

    let mut started: [(u32, &str); 6] = [(0, ""); 6];
    let mut count = 0;
    let begin = time_ms();
    for piece in text.split(',') {
        let command = piece.trim_matches(' ');
        if command.is_empty() {
            continue;
        }
        match spawn(command) {
            Some(pid) => {
                print("[run] started '");
                print(command);
                print("' as process ");
                print_num(pid as i64);
                print("\n");
                if !parallel {
                    report(command, wait(pid));
                } else if count < started.len() {
                    started[count] = (pid, command);
                    count += 1;
                }
            }
            None => {
                print("[run] could not start '");
                print(command);
                print("'\n");
            }
        }
    }
    for &(pid, command) in &started[..count] {
        report(command, wait(pid));
    }
    print("[run] finished in ");
    print_num(time_ms().wrapping_sub(begin) as i64);
    print(" ms\n");
    0
}
