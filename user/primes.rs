//! primes [-l] [limit]: counts primes with a sieve. A busy program: the
//! timer still preempts it, so the status bar keeps ticking while it runs.
//! -l lists every prime, one per line, for pipes: primes -l 100 | tail -n 3
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let list = has_flag(&args, "-l");
    let given = (1..args.len()).map(|i| args.get(i)).find(|word| *word != "-l");
    let limit = match given.map(parse_int) {
        None => 1_000_000,
        Some(Some(n)) if (2..=20_000_000).contains(&n) => n as usize,
        _ => {
            print("usage: primes [-l] [limit from 2 to 20000000]\n");
            return 2;
        }
    };

    // One byte per number, from fresh memory (zeroed = "maybe prime").
    let composite = match alloc(limit + 1) {
        Some(memory) => memory,
        None => {
            print("primes: not enough memory\n");
            return 1;
        }
    };

    let start = time_ms();
    let mut i = 2;
    while i * i <= limit {
        if composite[i] == 0 {
            let mut multiple = i * i;
            while multiple <= limit {
                composite[multiple] = 1;
                multiple += i;
            }
        }
        i += 1;
    }
    let mut count = 0;
    let mut largest = 0;
    let mut out = Output::new();
    for n in 2..=limit {
        if composite[n] == 0 {
            count += 1;
            largest = n;
            if list {
                out.num(n as i64);
                out.str("\n");
            }
        }
    }
    if list {
        return 0;
    }
    let elapsed = time_ms() - start;

    print("There are ");
    print_num(count as i64);
    print(" primes up to ");
    print_num(limit as i64);
    print("; the largest is ");
    print_num(largest as i64);
    print(". Took ");
    print_num(elapsed as i64);
    print(" ms.\n");
    0
}
