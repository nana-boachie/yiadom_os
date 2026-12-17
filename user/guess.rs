//! guess: a number-guessing game that reads what you type.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(_: Args) -> i32 {
    // The time since boot is unpredictable enough to pick the number.
    let mut seed = time_ms().wrapping_mul(2654435761) ^ (pid() << 16);
    seed ^= seed >> 13;
    let secret = (seed % 100) as i64 + 1;

    print("I'm thinking of a number from 1 to 100. Type q to give up.\n");
    let mut tries = 0;
    let mut line = [0u8; 32];
    loop {
        print("Your guess: ");
        let text = match read_line(&mut line) {
            Some(text) => text,
            None => "q", // the input ran out
        };
        if text.trim() == "q" {
            print("It was ");
            print_num(secret);
            print(". Bye!\n");
            return 1;
        }
        let guess = match parse_int(text) {
            Some(n) if (1..=100).contains(&n) => n,
            _ => {
                print("Please type a number from 1 to 100.\n");
                continue;
            }
        };
        tries += 1;
        if guess < secret {
            print("Higher.\n");
        } else if guess > secret {
            print("Lower.\n");
        } else {
            print("Correct! You got it in ");
            print_num(tries);
            print(if tries == 1 { " try.\n" } else { " tries.\n" });
            return 0;
        }
    }
}
