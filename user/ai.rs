//! ai: the tiny AI built into Yiadom.
//!   ai                      what it has learned
//!   ai learn [file|url...]  learn from files, web pages (http://) or piped text
//!   ai say [start...]       write text in the style it learned
//!   ai forget               start again from nothing
//! It also learns every command you type and suggests the rest in grey.
#![no_std]
#![no_main]

mod sys;
use sys::*;

/// Strips HTML down to its text as it streams past.
struct Html {
    in_tag: bool,
    name_done: bool,
    skipping: bool, // inside <script> or <style>
    tag: [u8; 8],
    tag_length: usize,
    in_entity: bool,
}

impl Html {
    fn new() -> Html {
        Html { in_tag: false, name_done: false, skipping: false, tag: [0; 8], tag_length: 0, in_entity: false }
    }

    fn end_tag(&mut self, out: &mut [u8], n: &mut usize) {
        self.in_tag = false;
        let tag = &self.tag[..self.tag_length];
        let is = |name: &[u8]| tag.eq_ignore_ascii_case(name);
        if is(b"script") || is(b"style") {
            self.skipping = true;
        } else if is(b"/script") || is(b"/style") {
            self.skipping = false;
        } else if !self.skipping
            && *n < out.len()
            && (is(b"p") || is(b"br") || is(b"li") || is(b"tr") || is(b"div") || tag.len() == 2 && tag[0] | 32 == b'h')
        {
            out[*n] = b'\n'; // paragraphs, breaks, list items, headings
            *n += 1;
        }
    }

    fn feed(&mut self, data: &[u8], out: &mut [u8]) -> usize {
        let mut n = 0;
        for &b in data {
            if self.in_tag {
                if b == b'>' {
                    self.end_tag(out, &mut n);
                } else if self.tag_length == 0 && !self.name_done && !(b.is_ascii_alphabetic() || b == b'/' || b == b'!') {
                    self.in_tag = false; // "1 < 2" is not a tag
                } else if b.is_ascii_whitespace() {
                    self.name_done = true;
                } else if !self.name_done {
                    if self.tag_length < self.tag.len() {
                        self.tag[self.tag_length] = b;
                        self.tag_length += 1;
                    } else {
                        self.name_done = true;
                    }
                }
            } else if b == b'<' {
                self.in_tag = true;
                self.name_done = false;
                self.tag_length = 0;
            } else if self.skipping {
            } else if self.in_entity {
                self.in_entity = b != b';' && b != b' ';
            } else if b == b'&' {
                self.in_entity = true;
                if n < out.len() {
                    out[n] = b' ';
                    n += 1;
                }
            } else if n < out.len() && (b >= 32 || b == b'\n') && b < 127 {
                out[n] = b;
                n += 1;
            }
        }
        n
    }
}

fn learn_url(url: &str) -> Result<usize, &'static str> {
    if url.starts_with("https://") {
        return Err("https needs encryption (TLS), which Yiadom doesn't have yet; try an http:// page");
    }
    let rest = &url[7..];
    let (host_port, path) = match rest.find('/') {
        Some(i) => (&rest[..i], &rest[i..]),
        None => (rest, "/"),
    };
    let (host, port) = match host_port.rfind(':') {
        Some(i) => (&host_port[..i], parse_int(&host_port[i + 1..]).unwrap_or(0) as u16),
        None => (host_port, 80),
    };
    if host.is_empty() || port == 0 {
        return Err("that doesn't look like a web address");
    }
    let ip = resolve(host).map_err(|e| if e == -1 { "no such host" } else { "offline: no network or no DNS answer" })?;
    let tcp = Tcp::connect(ip, port).map_err(|_| "couldn't connect to the server")?;
    let mut request = [0u8; 400];
    let mut length = 0;
    for part in ["GET ", path, " HTTP/1.0\r\nHost: ", host, "\r\nUser-Agent: yiadom-ai\r\nConnection: close\r\n\r\n"] {
        let part = &part.as_bytes()[..part.len().min(request.len() - length)];
        request[length..length + part.len()].copy_from_slice(part);
        length += part.len();
    }
    if !tcp.send(&request[..length]) {
        return Err("the connection broke");
    }
    let mut buffer = [0u8; 2048];
    let mut text = [0u8; 2048];
    let mut html = Html::new();
    let mut state = 0u32; // matches of "\r\n\r\n" before the body
    let mut status_checked = false;
    let mut learned = 0;
    loop {
        let n = match tcp.receive(&mut buffer) {
            Some(0) => break,
            Some(n) => n,
            None => return Err("the connection broke part way"),
        };
        let mut body = &buffer[..n];
        if state < 4 {
            if !status_checked {
                status_checked = true;
                if body.len() < 12 || body[9] != b'2' {
                    return Err(if body.len() >= 12 && body[9] == b'3' { "the page has moved (give its new address)" } else { "the server didn't send the page" });
                }
            }
            let mut i = 0;
            while i < body.len() && state < 4 {
                state = match (state, body[i]) {
                    (0 | 2, b'\r') => state + 1,
                    (1 | 3, b'\n') => state + 1,
                    (_, b'\r') => 1,
                    _ => 0,
                };
                i += 1;
            }
            body = &body[i..];
        }
        let made = html.feed(body, &mut text);
        ai_learn(&text[..made]);
        learned += made;
    }
    Ok(learned)
}

fn learn_file(path: &str) -> Result<usize, i32> {
    let file = File::open(path, READ_ONLY)?;
    let mut buffer = [0u8; 2048];
    let mut learned = 0;
    loop {
        let n = file.read(&mut buffer)? as usize;
        if n == 0 {
            return Ok(learned);
        }
        ai_learn(&buffer[..n]);
        learned += n;
    }
}

fn say_count(what: &str, n: usize) {
    let mut b = [0u8; 20];
    print("ai: learned ");
    print(num_text(n as i64, &mut b));
    print(" characters from ");
    print(what);
    print("\n");
}

fn main(args: Args) -> i32 {
    let command = if args.len() > 1 { args.get(1) } else { "" };
    match command {
        "" => {
            let s = ai_stats();
            let mut b = [0u8; 20];
            print("Tiny AI: a character model that learns as you use Yiadom.\n");
            print("  commands learned   ");
            print(num_text(s.commands as i64, &mut b));
            print("\n  text learned       ");
            print(num_text(s.text_chars as i64, &mut b));
            print(" characters\n  memory used        ");
            print(num_text((s.used as u64 * 100 / s.slots.max(1) as u64) as i64, &mut b));
            print("% of its 64 KiB\n\n");
            print("Type a command and it guesses the rest in grey: Right arrow takes it.\n");
            print("  ai learn file...      learn from files (or: cat notes.txt | ai learn)\n");
            print("  ai learn http://...   learn from a web page, when online\n");
            print("  ai say [start]        write text in the style it learned\n");
            print("  ai forget             start again from nothing\n");
            0
        }
        "learn" => {
            if args.len() == 2 {
                let mut buffer = [0u8; 2048];
                let mut learned = 0;
                loop {
                    let n = read_input(&mut buffer);
                    if n == 0 {
                        break;
                    }
                    ai_learn(&buffer[..n]);
                    learned += n;
                }
                say_count("the input", learned);
                return 0;
            }
            let mut status = 0;
            for i in 2..args.len() {
                let what = args.get(i);
                if what.starts_with("http://") || what.starts_with("https://") {
                    match learn_url(what) {
                        Ok(n) => say_count(what, n),
                        Err(message) => {
                            eprint("ai: ");
                            eprint(what);
                            eprint(": ");
                            eprint(message);
                            eprint("\n");
                            status = 1;
                        }
                    }
                } else {
                    match learn_file(what) {
                        Ok(n) => say_count(what, n),
                        Err(code) => {
                            fail("ai", what, code);
                            status = 1;
                        }
                    }
                }
            }
            status
        }
        "say" => {
            if ai_stats().text_chars < 200 {
                eprint("ai: it hasn't read enough yet; teach it with 'ai learn file' or 'ai learn http://...'\n");
                return 1;
            }
            let mut buffer = [0u8; 1024];
            let mut n = 0;
            for i in 2..args.len() {
                for &b in args.get(i).as_bytes() {
                    if n < 200 {
                        buffer[n] = b;
                        n += 1;
                    }
                }
                if n < 200 {
                    buffer[n] = b' ';
                    n += 1;
                }
            }
            let length = ai_say(&mut buffer);
            if let Ok(text) = core::str::from_utf8(&buffer[..length]) {
                print(text);
            }
            print("\n");
            0
        }
        "forget" => {
            ai_forget();
            print("ai: forgot everything it learned\n");
            0
        }
        _ => {
            eprint("usage: ai [learn [file|http://...]... | say [start] | forget]\n");
            2
        }
    }
}
