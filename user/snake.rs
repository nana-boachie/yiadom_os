//! snake: steer a growing snake to the food without hitting a wall or
//! yourself. Arrows or WASD steer, p pauses, Space starts again, q quits.
#![no_std]
#![no_main]

mod sys;
use sys::*;

const CELL: i32 = 16;
const TOP: i32 = 20; // the score line
const MAX_W: usize = 64;
const MAX_H: usize = 48;
const MAX_LEN: usize = MAX_W * MAX_H;

const BACK: u32 = 0x0E1014;
const BOARD: u32 = 0x161A20;
const BODY: u32 = 0x5FB85A;
const HEAD: u32 = 0x9BE38C;
const FOOD: u32 = 0xE5534B;
const TEXT: u32 = 0xC8CDD5;

struct Game {
    cols: i32,
    rows: i32,
    ox: i32,
    oy: i32,
    width: i32,
    height: i32,
    body: [(i8, i8); MAX_LEN], // a ring: head at `head`, tail `length - 1` behind it
    head: usize,
    length: usize,
    taken: [bool; MAX_LEN],
    dir: (i8, i8),
    next_dir: (i8, i8),
    food: (i8, i8),
    score: i32,
    best: i32,
    over: bool,
    paused: bool,
    waiting: bool, // a new game waits for the first arrow key
    seed: u32,
}

impl Game {
    fn random(&mut self, below: i32) -> i32 {
        self.seed = self.seed.wrapping_mul(1103515245).wrapping_add(12345);
        ((self.seed >> 16) % below.max(1) as u32) as i32
    }

    fn at(&self, i: usize) -> (i8, i8) {
        self.body[(self.head + MAX_LEN - i) % MAX_LEN]
    }

    fn index(&self, p: (i8, i8)) -> usize {
        p.1 as usize * MAX_W + p.0 as usize
    }

    fn cell(&self, w: &mut Window, p: (i8, i8), color: u32) {
        w.fill(self.ox + p.0 as i32 * CELL + 1, self.oy + p.1 as i32 * CELL + 1, CELL - 2, CELL - 2, color);
    }

    fn place_food(&mut self) {
        loop {
            let p = (self.random(self.cols) as i8, self.random(self.rows) as i8);
            if !self.taken[self.index(p)] {
                self.food = p;
                return;
            }
        }
    }

    fn reset(&mut self) {
        self.taken = [false; MAX_LEN];
        let start = ((self.cols / 2) as i8, (self.rows / 2) as i8);
        self.head = 2;
        self.length = 3;
        for i in 0..3 {
            let p = (start.0 - 2 + i as i8, start.1);
            self.body[i] = p;
            let at = self.index(p);
            self.taken[at] = true;
        }
        self.dir = (1, 0);
        self.next_dir = (1, 0);
        self.score = 0;
        self.over = false;
        self.paused = false;
        self.waiting = true;
        self.place_food();
    }

    fn draw_all(&self, w: &mut Window) {
        w.fill(0, 0, self.width, self.height, BACK);
        w.fill(self.ox, self.oy, self.cols * CELL, self.rows * CELL, BOARD);
        for i in 0..self.length {
            self.cell(w, self.at(i), if i == 0 { HEAD } else { BODY });
        }
        self.cell(w, self.food, FOOD);
        self.draw_score(w);
    }

    fn draw_score(&self, w: &mut Window) {
        let mut line = [b' '; 96];
        let mut at = 0;
        let (mut n1, mut n2) = ([0u8; 20], [0u8; 20]);
        for part in [
            "Score ", num_text(self.score as i64, &mut n1), "   Best ", num_text(self.best as i64, &mut n2),
            if self.over { "   Game over: Space plays again, q quits" }
            else if self.paused { "   Paused: p to go on" }
            else if self.waiting { "   Press an arrow key to start" }
            else { "   arrows steer, p pause, q quit" },
        ] {
            for &b in part.as_bytes() {
                if at < line.len() {
                    line[at] = b;
                    at += 1;
                }
            }
        }
        let fit = ((self.width - 8) / 8).max(0) as usize;
        let text = core::str::from_utf8(&line[..at.min(fit)]).unwrap_or("");
        w.fill(0, 0, self.width, TOP, BACK);
        w.text(4, 2, text, if self.over { FOOD } else { TEXT }, BACK);
    }

    /// One step forward; false when the game just ended.
    fn step(&mut self, w: &mut Window) -> bool {
        self.dir = self.next_dir;
        let head = self.at(0);
        let next = (head.0 + self.dir.0, head.1 + self.dir.1);
        let outside = next.0 < 0 || next.1 < 0 || next.0 as i32 >= self.cols || next.1 as i32 >= self.rows;
        let eats = next == self.food;
        if !eats {
            // the tail moves out of the way first
            let tail = self.at(self.length - 1);
            let at = self.index(tail);
            self.taken[at] = false;
            self.cell(w, tail, BOARD);
            self.length -= 1;
        }
        if outside || self.taken[self.index(next)] {
            self.over = true;
            if self.score > self.best {
                self.best = self.score;
            }
            self.cell(w, head, FOOD);
            self.draw_score(w);
            return false;
        }
        self.cell(w, head, BODY);
        self.head = (self.head + 1) % MAX_LEN;
        self.body[self.head] = next;
        self.length += 1;
        let at = self.index(next);
        self.taken[at] = true;
        self.cell(w, next, HEAD);
        if eats {
            self.score += 1;
            self.place_food();
            self.cell(w, self.food, FOOD);
            self.draw_score(w);
        }
        true
    }

    fn steer(&mut self, d: (i8, i8)) {
        if (d.0 + self.dir.0, d.1 + self.dir.1) != (0, 0) {
            self.next_dir = d; // no turning straight back into yourself
        }
    }

    fn delay(&self) -> u32 {
        (140 - self.score * 4).max(60) as u32
    }
}

static mut GAME: Game = Game {
    cols: 0, rows: 0, ox: 0, oy: 0, width: 0, height: 0,
    body: [(0, 0); MAX_LEN], head: 0, length: 0, taken: [false; MAX_LEN],
    dir: (0, 0), next_dir: (0, 0), food: (0, 0), score: 0, best: 0,
    over: false, paused: false, waiting: false, seed: 0,
}; // all zeros, so it takes no room in the program file

fn main(_: Args) -> i32 {
    let mut w = match Window::open() {
        Some(w) => w,
        None => {
            eprint("snake: needs the desktop and a free tile\n");
            return 1;
        }
    };
    #[allow(static_mut_refs)]
    let g = unsafe { &mut GAME };
    g.seed = time_ms() ^ (pid() << 16);
    let mut next_step = time_ms();
    loop {
        let now = time_ms();
        let wait = if g.cols == 0 || g.over || g.paused || g.waiting { u32::MAX } else { next_step.saturating_sub(now) };
        match w.event(wait) {
            None => {
                if !g.over && !g.paused && !g.waiting && g.cols > 0 {
                    g.step(&mut w);
                    next_step = time_ms() + g.delay();
                }
            }
            Some(Event::Redraw(width, height)) => {
                let fresh = g.cols == 0;
                let (cols, rows) = (((width - 8) / CELL).clamp(8, MAX_W as i32), ((height - TOP - 8) / CELL).clamp(6, MAX_H as i32));
                g.width = width;
                g.height = height;
                g.ox = (width - cols * CELL) / 2;
                g.oy = TOP + (height - TOP - rows * CELL) / 2;
                if fresh || cols != g.cols || rows != g.rows {
                    g.cols = cols; // a new size: a new game
                    g.rows = rows;
                    g.reset();
                }
                g.draw_all(&mut w);
                next_step = time_ms() + g.delay();
            }
            Some(Event::Key(k)) => {
                let steering = matches!(k, KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT)
                    || matches!(k as u8, b'w' | b'a' | b's' | b'd');
                if steering && g.waiting && !g.over {
                    g.waiting = false;
                    g.draw_score(&mut w);
                    next_step = time_ms() + g.delay();
                }
                match k {
                KEY_UP => g.steer((0, -1)),
                KEY_DOWN => g.steer((0, 1)),
                KEY_LEFT => g.steer((-1, 0)),
                KEY_RIGHT => g.steer((1, 0)),
                _ => match k as u8 {
                    b'w' => g.steer((0, -1)),
                    b's' => g.steer((0, 1)),
                    b'a' => g.steer((-1, 0)),
                    b'd' => g.steer((1, 0)),
                    b'p' if !g.over => {
                        g.paused = !g.paused;
                        g.draw_score(&mut w);
                        next_step = time_ms() + g.delay();
                    }
                    b' ' | b'\n' if g.over => {
                        g.reset();
                        g.draw_all(&mut w);
                        next_step = time_ms() + g.delay();
                    }
                    b'q' | 3 => return 0,
                    _ => {}
                },
                }
            }
            Some(Event::Close) => return 0,
            _ => {}
        }
    }
}
