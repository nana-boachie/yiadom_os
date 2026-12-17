//! ping host [count]: sends echo requests and times the replies.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn main(args: Args) -> i32 {
    if args.len() < 2 {
        eprint("usage: ping host [count]   (e.g. ping 10.0.2.2)\n");
        return 2;
    }
    let count = if args.len() > 2 { parse_int(args.get(2)).unwrap_or(4).clamp(1, 1000) } else { 4 } as u32;
    let ip = match resolve(args.get(1)) {
        Ok(ip) => ip,
        Err(_) => {
            eprint("ping: can't find that host\n");
            return 1;
        }
    };
    let mut b = [0u8; 16];
    let mut n = [0u8; 20];
    let mut replies = 0;
    for seq in 1..=count {
        let started = time_ms();
        print("seq ");
        print(num_text(seq as i64, &mut n));
        match ping(ip, seq, 2000) {
            Some(ms) => {
                replies += 1;
                print(": reply from ");
                print(ip_text(ip, &mut b));
                print(" in ");
                print(num_text(ms as i64, &mut n));
                print(" ms\n");
            }
            None => print(": no reply\n"),
        }
        let spent = time_ms().wrapping_sub(started);
        if seq < count && spent < 1000 {
            sleep(1000 - spent);
        }
    }
    print(num_text(count as i64, &mut n));
    print(" sent, ");
    print(num_text(replies as i64, &mut n));
    print(" replies\n");
    if replies > 0 { 0 } else { 1 }
}
