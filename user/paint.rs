//! paint [file]: draw with the mouse in a window. Left paints, right erases,
//! click a colour to pick it; s saves, c clears, q quits (saving first).
#![no_std]
#![no_main]

mod sys;
use sys::*;

const GW: i32 = 128; // the picture, in big pixels
const GH: i32 = 96;
const BAR: i32 = 22; // the colour bar along the top
const NOTE: i32 = 18; // the line of tips along the bottom
const MAGIC: &[u8; 4] = b"YPNT";
const SIZE: usize = (GW * GH) as usize;

const PALETTE: [u32; 16] = [
    0xFFFFFF, 0x000000, 0x7F7F7F, 0xC3C3C3, 0x880015, 0xED1C24, 0xFF7F27, 0xFFF200,
    0x22B14C, 0x00A2E8, 0x3F48CC, 0xA349A4, 0xB97A57, 0xFFAEC9, 0xB5E61D, 0x99D9EA,
];
const BACK: u32 = 0x16191E;
const TEXT: u32 = 0xC8CDD5;

struct Paint {
    pixels: &'static mut [u8],
    color: u8,
    cell: i32,
    ox: i32,
    oy: i32,
    width: i32,
    height: i32,
    changed: bool,
    last: Option<(i32, i32)>,
}

impl Paint {
    fn draw_cell(&self, w: &mut Window, x: i32, y: i32) {
        let c = self.pixels[(y * GW + x) as usize];
        w.fill(self.ox + x * self.cell, self.oy + y * self.cell, self.cell, self.cell, PALETTE[c as usize]);
    }

    fn draw_all(&self, w: &mut Window) {
        w.fill(0, 0, self.width, self.height, BACK);
        for y in 0..GH {
            let mut x = 0;
            while x < GW {
                // one fill for each run of the same colour
                let c = self.pixels[(y * GW + x) as usize];
                let mut end = x + 1;
                while end < GW && self.pixels[(y * GW + end) as usize] == c {
                    end += 1;
                }
                w.fill(self.ox + x * self.cell, self.oy + y * self.cell, (end - x) * self.cell, self.cell,
                       PALETTE[c as usize]);
                x = end;
            }
        }
        self.draw_bar(w, "");
    }

    fn draw_bar(&self, w: &mut Window, note: &str) {
        w.fill(0, 0, self.width, BAR, BACK);
        for (i, &c) in PALETTE.iter().enumerate() {
            let x = 4 + i as i32 * 20;
            if i as u8 == self.color {
                w.fill(x - 2, 1, 20, 20, 0x6FA8F5);
            }
            w.fill(x, 3, 16, 16, c);
        }
        let text = if note.is_empty() { "Left paints, right erases. s save, c clear, q quit" } else { note };
        let fit = (((self.width - 8) / 8).max(0) as usize).min(text.len());
        let y = self.height - NOTE + 1;
        w.fill(0, y, self.width, 16, BACK);
        if y > self.oy {
            w.text(4, y, &text[..fit], TEXT, BACK);
        }
    }

    /// The big pixel under (x, y), if any.
    fn cell_at(&self, x: i32, y: i32) -> Option<(i32, i32)> {
        if x < self.ox || y < self.oy {
            return None;
        }
        let (cx, cy) = ((x - self.ox) / self.cell, (y - self.oy) / self.cell);
        if cx < GW && cy < GH { Some((cx, cy)) } else { None }
    }

    fn set(&mut self, w: &mut Window, x: i32, y: i32, color: u8) {
        let at = (y * GW + x) as usize;
        if self.pixels[at] != color {
            self.pixels[at] = color;
            self.changed = true;
            self.draw_cell(w, x, y);
        }
    }

    /// Paints from the last point to (x, y), so fast strokes have no gaps.
    fn stroke(&mut self, w: &mut Window, x: i32, y: i32, buttons: u32) {
        let color = if buttons & 2 != 0 { 0 } else { self.color };
        let (mut x0, mut y0) = self.last.unwrap_or((x, y));
        let (dx, dy) = ((x - x0).abs(), -(y - y0).abs());
        let (sx, sy) = (if x0 < x { 1 } else { -1 }, if y0 < y { 1 } else { -1 });
        let mut error = dx + dy;
        loop {
            self.set(w, x0, y0, color);
            if x0 == x && y0 == y {
                break;
            }
            let e2 = 2 * error;
            if e2 >= dy {
                error += dy;
                x0 += sx;
            }
            if e2 <= dx {
                error += dx;
                y0 += sy;
            }
        }
        self.last = Some((x, y));
    }

    fn save(&mut self, path: &str) -> bool {
        let file = match File::open(path, WRITE_ONLY | CREATE | TRUNCATE) {
            Ok(file) => file,
            Err(_) => return false,
        };
        let ok = file.write(MAGIC).is_ok() && file.write(self.pixels).is_ok();
        if ok {
            self.changed = false;
        }
        ok
    }

    fn load(&mut self, path: &str) {
        if let Ok(file) = File::open(path, READ_ONLY) {
            let mut magic = [0u8; 4];
            if matches!(file.read(&mut magic), Ok(4)) && &magic == MAGIC {
                let _ = file.read(self.pixels);
            }
        }
    }
}

fn main(args: Args) -> i32 {
    let path = if args.len() > 1 { args.get(1) } else { "/home/picture.pnt" };
    let pixels = match alloc(SIZE) {
        Some(p) => p,
        None => return 1,
    };
    let mut w = match Window::open() {
        Some(w) => w,
        None => {
            eprint("paint: needs the desktop and a free tile\n");
            return 1;
        }
    };
    let mut p = Paint { pixels, color: 1, cell: 1, ox: 0, oy: BAR, width: 0, height: 0, changed: false, last: None };
    for b in p.pixels.iter_mut() {
        *b = 0;
    }
    p.load(path);
    loop {
        match w.wait() {
            Event::Redraw(width, height) => {
                let cell = ((width - 8) / GW).min((height - BAR - NOTE - 4) / GH).max(1);
                p = Paint {
                    cell,
                    ox: (width - GW * cell) / 2,
                    oy: BAR + (height - BAR - NOTE - GH * cell) / 2,
                    width,
                    height,
                    ..p
                };
                p.draw_all(&mut w);
            }
            Event::MouseDown(x, y, buttons) => {
                if y < BAR {
                    let i = (x - 4) / 20;
                    if x >= 4 && (0..16).contains(&i) {
                        p.color = i as u8;
                        p.draw_bar(&mut w, "");
                    }
                } else if let Some((cx, cy)) = p.cell_at(x, y) {
                    p.last = None;
                    p.stroke(&mut w, cx, cy, buttons);
                }
            }
            Event::MouseMove(x, y, buttons) if buttons & 3 != 0 => {
                if let Some((cx, cy)) = p.cell_at(x, y) {
                    p.stroke(&mut w, cx, cy, buttons);
                } else {
                    p.last = None;
                }
            }
            Event::MouseUp(..) => p.last = None,
            Event::Key(k) if k == b's' as u16 => {
                let note = if p.save(path) { "saved" } else { "could not save" };
                p.draw_bar(&mut w, note);
            }
            Event::Key(k) if k == b'c' as u16 => {
                for b in p.pixels.iter_mut() {
                    *b = 0;
                }
                p.changed = true;
                p.draw_all(&mut w);
            }
            Event::Key(3) | Event::Close => {
                if p.changed {
                    p.save(path);
                }
                return 0;
            }
            Event::Key(k) if k == b'q' as u16 => {
                if p.changed {
                    p.save(path);
                }
                return 0;
            }
            _ => {}
        }
    }
}
