//! hello: proves programs work. Prints its process ID and arguments.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    print("Hello from Rust, running in ring 3 as process ");
    print_num(pid() as i64);
    print(".\n");
    if args.len() > 1 {
        print("You gave me ");
        print_num(args.len() as i64 - 1);
        print(" argument(s):");
        for i in 1..args.len() {
            print(" [");
            print(args.get(i));
            print("]");
        }
        print("\n");
    }
    0
}
