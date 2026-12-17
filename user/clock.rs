//! clock: an analogue clock in a window of its own, with the date.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const FACE: u32 = 0x1B1F26;
const BACK: u32 = 0x0E1014;
const TICKS: u32 = 0x5C6370;
const HOUR: u32 = 0xE6E6E6;
const MINUTE: u32 = 0xB8C4D6;
const SECOND: u32 = 0xE5534B;

/// sin(6° * i) * 1024: one entry per minute mark of the first quarter.
const SIN: [i32; 16] = [0, 107, 213, 316, 416, 512, 602, 685, 761, 828, 887, 935, 974, 1002, 1018, 1024];

/// sin and cos of the angle of minute mark `i` (0 at 12 o'clock, clockwise), times 1024.
fn mark(i: u32) -> (i32, i32) {
    let i = i % 60;
    let sin = match i {
        0..=15 => SIN[i as usize],
        16..=30 => SIN[(30 - i) as usize],
        31..=45 => -SIN[(i - 30) as usize],
        _ => -SIN[(60 - i) as usize],
    };
    let cos = match (i + 15) % 60 {
        j @ 0..=15 => SIN[j as usize],
        j @ 16..=30 => SIN[(30 - j) as usize],
        j @ 31..=45 => -SIN[(j - 30) as usize],
        j => -SIN[(60 - j) as usize],
    };
    (sin, cos)
}

struct Clock {
    cx: i32,
    cy: i32,
    radius: i32,
    width: i32,
    height: i32,
}

impl Clock {
    /// A point `length` (in 1/1024ths of the radius) along mark `i`, plus a sideways offset.
    fn point(&self, i: u32, length: i32, side: i32) -> (i32, i32) {
        let (s, c) = mark(i);
        let r = self.radius * length / 1024;
        (self.cx + s * r / 1024 + c * side / 1024, self.cy - c * r / 1024 + s * side / 1024)
    }

    fn hand(&self, w: &mut Window, at: u32, length: i32, thickness: i32, color: u32) {
        let (x0, y0) = self.point(at, 0, 0);
        let (x1, y1) = self.point(at, length, 0);
        for dx in -thickness..=thickness {
            for dy in -thickness..=thickness {
                w.line(x0 + dx, y0 + dy, x1 + dx, y1 + dy, color);
            }
        }
    }

    fn face(&self, w: &mut Window) {
        w.fill(0, 0, self.width, self.height, BACK);
        // the dial: a filled disc, one row at a time
        let r = self.radius + 6;
        for dy in -r..=r {
            let mut dx = 0;
            while (dx + 1) * (dx + 1) + dy * dy <= r * r {
                dx += 1;
            }
            w.fill(self.cx - dx, self.cy + dy, 2 * dx + 1, 1, FACE);
        }
        for i in 0..60 {
            let inner = if i % 5 == 0 { 880 } else { 960 };
            let (x0, y0) = self.point(i, inner, 0);
            let (x1, y1) = self.point(i, 1010, 0);
            w.line(x0, y0, x1, y1, if i % 5 == 0 { HOUR } else { TICKS });
        }
    }

    fn hands(&self, w: &mut Window, now: &Date, color: Option<u32>) {
        let hour = (now.hour % 12) * 5 + now.minute / 12;
        self.hand(w, hour, 520, 2, color.unwrap_or(HOUR));
        self.hand(w, now.minute, 780, 1, color.unwrap_or(MINUTE));
        self.hand(w, now.second, 860, 0, color.unwrap_or(SECOND));
        w.fill(self.cx - 3, self.cy - 3, 7, 7, color.unwrap_or(SECOND));
    }

    fn caption(&self, w: &mut Window, now: &Date) {
        const DAYS: [&str; 7] = ["Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"];
        const MONTHS: [&str; 12] = [
            "January", "February", "March", "April", "May", "June", "July", "August", "September",
            "October", "November", "December",
        ];
        let mut text = [b' '; 40];
        let mut at = 0;
        let mut put = |s: &str| {
            for &b in s.as_bytes() {
                if at < text.len() {
                    text[at] = b;
                    at += 1;
                }
            }
        };
        let mut n = [0u8; 20];
        put(DAYS[(now.weekday % 7) as usize]);
        put(" ");
        put(num_text(now.day as i64, &mut n));
        put(" ");
        put(MONTHS[((now.month + 11) % 12) as usize]);
        put(" ");
        put(num_text(now.year as i64, &mut n));
        let date = core::str::from_utf8(&text[..at]).unwrap_or("");
        let y = self.cy + self.radius + 18;
        if y + 36 <= self.height {
            w.fill(0, y, self.width, 36, BACK);
            w.text((self.width - date.len() as i32 * 8) / 2, y, date, MINUTE, BACK);
            let mut clock = [b'0'; 8];
            for (k, v) in [now.hour, now.minute, now.second].iter().enumerate() {
                clock[k * 3] = b'0' + (v / 10) as u8;
                clock[k * 3 + 1] = b'0' + (v % 10) as u8;
                if k < 2 {
                    clock[k * 3 + 2] = b':';
                }
            }
            let time = core::str::from_utf8(&clock).unwrap_or("");
            w.text((self.width - 64) / 2, y + 18, time, HOUR, BACK);
        }
    }
}

fn main(_: Args) -> i32 {
    let mut w = match Window::open() {
        Some(w) => w,
        None => {
            eprint("clock: needs the desktop and a free tile\n");
            return 1;
        }
    };
    let mut clock = Clock { cx: 0, cy: 0, radius: 0, width: 0, height: 0 };
    let mut shown: Option<Date> = None;
    loop {
        let now = date();
        let changed = shown.as_ref().map_or(true, |s| s.second != now.second || s.minute != now.minute);
        if clock.radius > 0 && changed {
            if let Some(old) = shown.as_ref() {
                clock.hands(&mut w, old, Some(FACE)); // rub out the old hands
            }
            clock.hands(&mut w, &now, None);
            clock.caption(&mut w, &now);
            shown = Some(now);
        }
        match w.event(200) {
            Some(Event::Redraw(width, height)) => {
                let size = if width < height - 60 { width } else { height - 60 };
                clock = Clock {
                    cx: width / 2,
                    cy: (height - 44) / 2,
                    radius: (size / 2 - 16).max(20),
                    width,
                    height,
                };
                clock.face(&mut w);
                shown = None;
            }
            Some(Event::Close) | Some(Event::Key(3)) | Some(Event::Key(0x71)) => return 0, // Ctrl+C, q
            _ => {}
        }
    }
}
