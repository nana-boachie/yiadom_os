//! host name...: looks up the address of each name through DNS.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    if args.len() < 2 {
        eprint("usage: host name...   (e.g. host example.com)\n");
        return 2;
    }
    let mut status = 0;
    for i in 1..args.len() {
        let name = args.get(i);
        let mut b = [0u8; 16];
        match resolve(name) {
            Ok(ip) => {
                print(name);
                print(" is ");
                print(ip_text(ip, &mut b));
                print("\n");
            }
            Err(e) => {
                eprint("host: ");
                eprint(name);
                eprint(if e == -1 { ": no such name\n" } else { ": no answer (is the network up? try 'net')\n" });
                status = 1;
            }
        }
    }
    status
}
