//! cal [month year]: a calendar for this month, or the one you name.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const MONTHS: [&str; 12] = [
    "January", "February", "March", "April", "May", "June", "July", "August", "September",
    "October", "November", "December",
];

fn leap(year: i32) -> bool {
    (year % 4 == 0 && year % 100 != 0) || year % 400 == 0
}

fn days_in(month: i32, year: i32) -> i32 {
    match month {
        2 if leap(year) => 29,
        2 => 28,
        4 | 6 | 9 | 11 => 30,
        _ => 31,
    }
}

/// 0 = Sunday, by Sakamoto's method.
fn weekday(year: i32, month: i32, day: i32) -> i32 {
    const T: [i32; 12] = [0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4];
    let y = if month < 3 { year - 1 } else { year };
    (y + y / 4 - y / 100 + y / 400 + T[month as usize - 1] + day) % 7
}

fn main(args: Args) -> i32 {
    let now = date();
    let (month, year) = match args.len() {
        1 => (now.month as i32, now.year as i32),
        3 => match (parse_int(args.get(1)), parse_int(args.get(2))) {
            (Some(m), Some(y)) if (1..=12).contains(&m) && (1..=9999).contains(&y) => (m as i32, y as i32),
            _ => {
                eprint("usage: cal [month year], e.g. cal 3 2027\n");
                return 2;
            }
        },
        _ => {
            eprint("usage: cal [month year], e.g. cal 3 2027\n");
            return 2;
        }
    };
    let is_now = month == now.month as i32 && year == now.year as i32;

    let mut out = Output::new();
    let title_length = MONTHS[month as usize - 1].len() + 5;
    for _ in 0..(20 - title_length.min(20)) / 2 {
        out.str(" ");
    }
    out.str(MONTHS[month as usize - 1]);
    out.str(" ");
    out.num(year as i64);
    out.str("\nSu Mo Tu We Th Fr Sa\n");
    let first = weekday(year, month, 1);
    for _ in 0..first {
        out.str("   ");
    }
    for day in 1..=days_in(month, year) {
        let today = is_now && day == now.day as i32;
        if today {
            out.color(0x70); // dark on light: today
        }
        out.num_right(day as i64, 2);
        if today {
            out.color(0x07);
        }
        out.str(if (first + day) % 7 == 0 { "\n" } else { " " });
    }
    if (first + days_in(month, year)) % 7 != 0 {
        out.str("\n");
    }
    0
}
