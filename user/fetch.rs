//! fetch http://host[:port]/path [file]: downloads a web page over HTTP.
#![no_std]
#![no_main]

mod sys;
use sys::*;

fn find(haystack: &[u8], needle: &[u8]) -> Option<usize> {
    haystack.windows(needle.len()).position(|w| w == needle)
}

/// The value of header `name` (lower case, with ':') in `headers`.
fn header<'a>(headers: &'a [u8], name: &[u8]) -> Option<&'a [u8]> {
    for line in headers.split(|&b| b == b'\n') {
        if line.len() > name.len() && line[..name.len()].eq_ignore_ascii_case(name) {
            let value = &line[name.len()..];
            let start = value.iter().position(|&b| b != b' ').unwrap_or(value.len());
            let end = value.iter().rposition(|&b| b != b'\r' && b != b' ').map_or(start, |e| e + 1);
            return Some(&value[start..end.max(start)]);
        }
    }
    None
}

enum Fetched {
    Done,
    Redirect([u8; 256], usize),
    Failed,
}

fn fetch(url: &str, save: Option<&File>) -> Fetched {
    if url.starts_with("https://") {
        eprint("fetch: https needs encryption (TLS), which Yiadom doesn't have yet; try http://\n");
        return Fetched::Failed;
    }
    let rest = url.strip_prefix("http://").unwrap_or(url);
    let (host_port, path) = match rest.find('/') {
        Some(i) => (&rest[..i], &rest[i..]),
        None => (rest, "/"),
    };
    let (host, port) = match host_port.rfind(':') {
        Some(i) => (&host_port[..i], parse_int(&host_port[i + 1..]).unwrap_or(0) as u16),
        None => (host_port, 80),
    };
    if host.is_empty() || port == 0 {
        eprint("fetch: that doesn't look like a web address\n");
        return Fetched::Failed;
    }
    let ip = match resolve(host) {
        Ok(ip) => ip,
        Err(-1) => {
            eprint("fetch: no such host\n");
            return Fetched::Failed;
        }
        Err(_) => {
            eprint("fetch: no answer from DNS (is the network up? try 'net')\n");
            return Fetched::Failed;
        }
    };
    let tcp = match Tcp::connect(ip, port) {
        Ok(tcp) => tcp,
        Err(e) => {
            eprint(match e {
                -1 => "fetch: the server refused the connection\n",
                -2 => "fetch: the server didn't answer\n",
                _ => "fetch: no network\n",
            });
            return Fetched::Failed;
        }
    };
    let mut request = [0u8; 512];
    let mut length = 0;
    for part in ["GET ", path, " HTTP/1.0\r\nHost: ", host, "\r\nUser-Agent: yiadom-fetch\r\nConnection: close\r\n\r\n"] {
        let part = &part.as_bytes()[..part.len().min(request.len() - length)];
        request[length..length + part.len()].copy_from_slice(part);
        length += part.len();
    }
    if !tcp.send(&request[..length]) {
        eprint("fetch: the connection broke\n");
        return Fetched::Failed;
    }

    // The headers come first, ending in an empty line.
    let mut head = [0u8; 4096];
    let mut have = 0;
    let body_start = loop {
        match tcp.receive(&mut head[have..]) {
            Some(n) if n > 0 => have += n,
            _ => {
                eprint("fetch: no proper answer from the server\n");
                return Fetched::Failed;
            }
        }
        if let Some(end) = find(&head[..have], b"\r\n\r\n") {
            break end + 4;
        }
        if have == head.len() {
            eprint("fetch: the answer's headers are too long\n");
            return Fetched::Failed;
        }
    };
    let status_line = head[..have].split(|&b| b == b'\r').next().unwrap_or(&[]);
    let code = status_line.get(9..12).and_then(|c| core::str::from_utf8(c).ok()).and_then(parse_int).unwrap_or(0);
    if (300..400).contains(&code) {
        if let Some(location) = header(&head[..body_start], b"location:") {
            let mut to = [0u8; 256];
            let length = location.len().min(255);
            to[..length].copy_from_slice(&location[..length]);
            return Fetched::Redirect(to, length);
        }
    }
    if !(200..300).contains(&code) {
        eprint("fetch: the server says ");
        eprint(core::str::from_utf8(status_line.get(9..).unwrap_or(&[])).unwrap_or("?"));
        eprint("\n");
        return Fetched::Failed;
    }

    let mut out = Output::new();
    let mut total = 0;
    let mut write = |data: &[u8]| {
        total += data.len();
        match save {
            Some(file) => file.write(data).is_ok(),
            None => {
                out.bytes(data);
                true
            }
        }
    };
    if !write(&head[body_start..have]) {
        eprint("fetch: couldn't write the file\n");
        return Fetched::Failed;
    }
    let mut buffer = [0u8; 4096];
    loop {
        match tcp.receive(&mut buffer) {
            Some(0) => break,
            Some(n) => {
                if !write(&buffer[..n]) {
                    eprint("fetch: couldn't write the file\n");
                    return Fetched::Failed;
                }
            }
            None => {
                eprint("fetch: the connection broke part way\n");
                return Fetched::Failed;
            }
        }
    }
    if save.is_some() {
        let mut n = [0u8; 20];
        eprint("fetch: saved ");
        eprint(num_text(total as i64, &mut n));
        eprint(" bytes\n");
    }
    Fetched::Done
}

fn main(args: Args) -> i32 {
    if args.len() < 2 {
        eprint("usage: fetch http://host[:port]/path [file]   (e.g. fetch http://example.com/)\n");
        return 2;
    }
    let file = if args.len() > 2 {
        match File::open(args.get(2), WRITE_ONLY | CREATE | TRUNCATE) {
            Ok(file) => Some(file),
            Err(code) => {
                fail("fetch", args.get(2), code);
                return 1;
            }
        }
    } else {
        None
    };
    let mut url = [0u8; 256];
    let first = args.get(1).as_bytes();
    let mut length = first.len().min(256);
    url[..length].copy_from_slice(&first[..length]);
    for _ in 0..4 {
        let text = core::str::from_utf8(&url[..length]).unwrap_or("");
        match fetch(text, file.as_ref()) {
            Fetched::Done => return 0,
            Fetched::Failed => return 1,
            Fetched::Redirect(to, n) => {
                eprint("fetch: moved to ");
                eprint(core::str::from_utf8(&to[..n]).unwrap_or("?"));
                eprint("\n");
                url = to;
                length = n;
            }
        }
    }
    eprint("fetch: too many redirects\n");
    1
}
