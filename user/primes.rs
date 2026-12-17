//! primes [limit]: counts primes with a sieve. A busy program: the timer
//! still preempts it, so the status bar keeps ticking while it runs.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    let limit = match args.len() {
        1 => 1_000_000,
        _ => match parse_int(args.get(1)) {
            Some(n) if (2..=20_000_000).contains(&n) => n as usize,
            _ => {
                print("usage: primes [limit from 2 to 20000000]\n");
                return 2;
            }
        },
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
    for n in 2..=limit {
        if composite[n] == 0 {
            count += 1;
            largest = n;
        }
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
