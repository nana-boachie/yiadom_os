//! The network stack: Ethernet, ARP, IPv4, ICMP (ping), UDP, a DHCP client
//! (to get an address) and a DNS client (to look up names). TCP is in tcp.rs.
//!
//! A kernel task, "net", checks the card every 10 ms, handles what arrived
//! and runs the timers. Everything here runs with interrupts off (`with`), so
//! the task and programs' system calls never see the state half changed.
//! Addresses are u32s in host order: 10.0.2.15 is 0x0A00020F.
use crate::c::{self, NoInterrupts};
use crate::e1000::E1000;
use crate::tcp;

pub const BROADCAST: u32 = 0xFFFF_FFFF;
const ETH: usize = 14; // Ethernet header
const IP: usize = 20; // IPv4 header, no options
pub const HEADERS: usize = ETH + IP;
pub const MTU: usize = 1500;

const ICMP: u8 = 1;
pub const TCP: u8 = 6;
const UDP: u8 = 17;

const DHCP_CLIENT: u16 = 68;
const DHCP_SERVER: u16 = 67;
const DNS_PORT: u16 = 0xD5D5; // our end of DNS queries
const PING_ID: u16 = 0x5944;

pub struct Net {
    pub card: Option<E1000>,
    pub ip: u32,
    pub mask: u32,
    pub gateway: u32,
    pub dns: u32,
    arp: [(u32, [u8; 6]); 8],
    arp_next: usize,
    arp_asked: (u32, u32), // (address, when) of the last request, to not flood
    ip_id: u16,
    dhcp_xid: u32,
    dhcp_offer: (u32, u32), // (address, server)
    dhcp_sent: u32,         // when; 0 = bound (or never)
    dhcp_state: u8,         // 0 start, 1 discovering, 2 requesting, 3 bound
    ping: (u16, u32, u32),  // (sequence, sent at, round trip + 1; 0 = no reply yet)
    dns_id: u16,
    dns_busy: bool,
    dns_answer: Option<u32>, // Some(0): the name doesn't exist
    pub tcp: tcp::Table,
}

static mut NET: Net = Net {
    card: None,
    ip: 0,
    mask: 0,
    gateway: 0,
    dns: 0,
    arp: [(0, [0; 6]); 8],
    arp_next: 0,
    arp_asked: (0, 0),
    ip_id: 0,
    dhcp_xid: 0,
    dhcp_offer: (0, 0),
    dhcp_sent: 0,
    dhcp_state: 0,
    ping: (0, 0, 0),
    dns_id: 0,
    dns_busy: false,
    dns_answer: None,
    tcp: tcp::Table::new(),
};

/// Runs `f` on the network state with interrupts off.
pub fn with<R>(f: impl FnOnce(&mut Net) -> R) -> R {
    let _guard = NoInterrupts::new();
    f(unsafe { &mut *(&raw mut NET) })
}

pub fn now() -> u32 {
    unsafe { c::timer_milliseconds() }
}

/// Waits (10 ms at a time) until `check` gives an answer or `timeout_ms` passes.
pub fn wait_for<R>(timeout_ms: u32, mut check: impl FnMut(&mut Net) -> Option<R>) -> Option<R> {
    let start = now();
    loop {
        if let Some(answer) = with(&mut check) {
            return Some(answer);
        }
        if now().wrapping_sub(start) >= timeout_ms {
            return None;
        }
        unsafe { c::task_sleep(10) };
    }
}

// ---- bytes ------------------------------------------------------------------

pub fn get16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

pub fn get32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

pub fn put16(b: &mut [u8], at: usize, v: u16) {
    b[at..at + 2].copy_from_slice(&v.to_be_bytes());
}

pub fn put32(b: &mut [u8], at: usize, v: u32) {
    b[at..at + 4].copy_from_slice(&v.to_be_bytes());
}

/// The Internet checksum: the ones' complement of the ones' complement sum
/// of 16-bit words. `sum` carries on from an earlier part (a pseudo-header).
pub fn checksum(data: &[u8], mut sum: u32) -> u16 {
    for pair in data.chunks(2) {
        sum += (pair[0] as u32) << 8 | *pair.get(1).unwrap_or(&0) as u32;
    }
    while sum >> 16 != 0 {
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    !(sum as u16)
}

/// The sum of the pseudo-header UDP and TCP checksums start from.
pub fn pseudo_sum(src: u32, dst: u32, protocol: u8, length: usize) -> u32 {
    (src >> 16) + (src & 0xFFFF) + (dst >> 16) + (dst & 0xFFFF) + protocol as u32 + length as u32
}

// ---- sending ------------------------------------------------------------------

impl Net {
    fn mac(&self) -> [u8; 6] {
        self.card.as_ref().map_or([0; 6], |c| c.mac)
    }

    fn arp_lookup(&self, ip: u32) -> Option<[u8; 6]> {
        self.arp.iter().find(|e| e.0 == ip && ip != 0).map(|e| e.1)
    }

    fn arp_learn(&mut self, ip: u32, mac: [u8; 6]) {
        if ip == 0 {
            return;
        }
        if let Some(entry) = self.arp.iter_mut().find(|e| e.0 == ip) {
            entry.1 = mac;
        } else {
            self.arp[self.arp_next] = (ip, mac);
            self.arp_next = (self.arp_next + 1) % self.arp.len();
        }
    }

    /// Fills in an Ethernet header and sends `length` bytes after it.
    fn send_frame(&mut self, to: [u8; 6], kind: u16, length: usize, fill: impl FnOnce(&mut [u8])) {
        let mac = self.mac();
        let Some(card) = self.card.as_mut() else { return };
        let Some(buffer) = card.send_buffer() else { return };
        buffer[0..6].copy_from_slice(&to);
        buffer[6..12].copy_from_slice(&mac);
        put16(buffer, 12, kind);
        fill(&mut buffer[ETH..ETH + length]);
        card.send(ETH + length);
    }

    fn arp_send(&mut self, op: u16, to_mac: [u8; 6], to_ip: u32) {
        let (mac, ip) = (self.mac(), self.ip);
        let frame_to = if op == 1 { [0xFF; 6] } else { to_mac };
        self.send_frame(frame_to, 0x0806, 28, |p| {
            p[..8].copy_from_slice(&[0, 1, 8, 0, 6, 4, 0, op as u8]); // Ethernet, IPv4
            p[8..14].copy_from_slice(&mac);
            put32(p, 14, ip);
            p[18..24].copy_from_slice(&to_mac);
            put32(p, 24, to_ip);
        });
    }

    /// Asks who has `ip` (at most once every 200 ms for the same address).
    pub fn arp_ask(&mut self, ip: u32) {
        let t = now();
        if self.arp_asked.0 != ip || t.wrapping_sub(self.arp_asked.1) > 200 {
            self.arp_asked = (ip, t);
            self.arp_send(1, [0; 6], ip);
        }
    }

    /// Sends an IPv4 packet whose payload `fill` writes (it gets the payload
    /// and the source and destination addresses, for checksums). Returns
    /// false if the next hop's hardware address isn't known yet: an ARP
    /// request has gone out, and the caller should try again a little later.
    pub fn send_ip(&mut self, dst: u32, protocol: u8, length: usize, fill: impl FnOnce(&mut [u8], u32, u32)) -> bool {
        let hop = if dst == BROADCAST || (dst ^ self.ip) & self.mask == 0 { dst } else { self.gateway };
        let to = if dst == BROADCAST {
            [0xFF; 6]
        } else if let Some(mac) = self.arp_lookup(hop) {
            mac
        } else {
            self.arp_ask(hop);
            return false;
        };
        self.ip_id = self.ip_id.wrapping_add(1);
        let (src, id) = (self.ip, self.ip_id);
        self.send_frame(to, 0x0800, IP + length, |p| {
            p[..IP].copy_from_slice(&[0x45, 0, 0, 0, 0, 0, 0x40, 0, 64, protocol, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0]);
            put16(p, 2, (IP + length) as u16);
            put16(p, 4, id);
            put32(p, 12, src);
            put32(p, 16, dst);
            let sum = checksum(&p[..IP], 0);
            put16(p, 10, sum);
            fill(&mut p[IP..], src, dst);
        });
        true
    }

    fn send_udp(&mut self, dst: u32, src_port: u16, dst_port: u16, length: usize, fill: impl FnOnce(&mut [u8])) -> bool {
        self.send_ip(dst, UDP, 8 + length, |p, src, dst| {
            put16(p, 0, src_port);
            put16(p, 2, dst_port);
            put16(p, 4, (8 + length) as u16);
            put16(p, 6, 0);
            fill(&mut p[8..]);
            let sum = checksum(p, pseudo_sum(src, dst, UDP, 8 + length));
            put16(p, 6, if sum == 0 { 0xFFFF } else { sum });
        })
    }

    fn send_ping(&mut self, dst: u32, sequence: u16) -> bool {
        self.send_ip(dst, ICMP, 8 + 32, |p, _, _| {
            p[..8].copy_from_slice(&[8, 0, 0, 0, (PING_ID >> 8) as u8, PING_ID as u8, 0, 0]);
            put16(p, 6, sequence);
            for (i, b) in p[8..].iter_mut().enumerate() {
                *b = b'a' + (i % 26) as u8;
            }
            let sum = checksum(p, 0);
            put16(p, 2, sum);
        })
    }

    // ---- DHCP: asking the network for an address --------------------------------

    fn dhcp_send(&mut self, kind: u8) {
        let (mac, xid, (offer, server)) = (self.mac(), self.dhcp_xid, self.dhcp_offer);
        self.dhcp_sent = now().max(1);
        self.send_udp(BROADCAST, DHCP_CLIENT, DHCP_SERVER, 300, |p| {
            p.fill(0);
            p[..4].copy_from_slice(&[1, 1, 6, 0]); // a request, Ethernet addresses
            put32(p, 4, xid);
            put16(p, 10, 0x8000); // answer by broadcast: we have no address yet
            p[28..34].copy_from_slice(&mac);
            let mut o = 236;
            let mut option = |bytes: &[u8]| {
                p[o..o + bytes.len()].copy_from_slice(bytes);
                o += bytes.len();
            };
            option(&[99, 130, 83, 99, 53, 1, kind, 55, 3, 1, 3, 6]); // magic, type, want: mask, router, DNS
            if kind == 3 {
                option(&[50, 4]);
                option(&offer.to_be_bytes());
                option(&[54, 4]);
                option(&server.to_be_bytes());
            }
            option(&[255]);
        });
    }

    fn dhcp_receive(&mut self, m: &[u8]) {
        if m.len() < 240 || m[0] != 2 || get32(m, 4) != self.dhcp_xid || get32(m, 236) != 0x6382_5363 {
            return;
        }
        let (mut kind, mut server, mut mask, mut router, mut dns) = (0, 0, 0, 0, 0);
        let mut o = 240;
        while o + 1 < m.len() && m[o] != 255 {
            if m[o] == 0 {
                o += 1;
                continue;
            }
            let length = m[o + 1] as usize;
            let value = &m[(o + 2).min(m.len())..(o + 2 + length).min(m.len())];
            let first = if value.len() >= 4 { get32(value, 0) } else { 0 };
            match m[o] {
                53 if !value.is_empty() => kind = value[0],
                54 => server = first,
                1 => mask = first,
                3 => router = first,
                6 => dns = first,
                _ => {}
            }
            o += 2 + length;
        }
        let offered = get32(m, 16);
        match (kind, self.dhcp_state) {
            (2, 1) => {
                self.dhcp_offer = (offered, server);
                self.dhcp_state = 2;
                self.dhcp_send(3);
            }
            (5, 2) => {
                (self.ip, self.mask, self.gateway, self.dns) = (offered, mask, router, dns);
                self.dhcp_state = 3;
                self.arp_ask(router); // most traffic goes through it
            }
            (6, _) => self.dhcp_state = 0, // refused: start again
            _ => {}
        }
    }

    // ---- receiving --------------------------------------------------------------

    fn receive(&mut self, frame: &[u8]) {
        if frame.len() < ETH {
            return;
        }
        let p = &frame[ETH..];
        match get16(frame, 12) {
            0x0806 if p.len() >= 28 => {
                let (op, sender_ip, target_ip) = (get16(p, 6), get32(p, 14), get32(p, 24));
                let mut sender = [0u8; 6];
                sender.copy_from_slice(&p[8..14]);
                self.arp_learn(sender_ip, sender);
                if op == 1 && target_ip == self.ip && self.ip != 0 {
                    self.arp_send(2, sender, sender_ip);
                }
            }
            0x0800 if p.len() >= IP && p[0] >> 4 == 4 => {
                let header = (p[0] & 15) as usize * 4;
                let total = (get16(p, 2) as usize).min(p.len());
                let (src, dst) = (get32(p, 12), get32(p, 16));
                let fragment = get16(p, 6) & 0x3FFF != 0;
                let for_us = dst == self.ip || dst == BROADCAST || self.ip == 0 || dst == self.ip | !self.mask;
                if header < IP || total < header || fragment || !for_us || checksum(&p[..header], 0) != 0 {
                    return;
                }
                let data = &p[header..total];
                match p[9] {
                    ICMP => self.icmp_receive(src, data),
                    UDP if data.len() >= 8 => {
                        let body = &data[8..(get16(data, 4) as usize).clamp(8, data.len())];
                        match get16(data, 2) {
                            DHCP_CLIENT => self.dhcp_receive(body),
                            DNS_PORT => self.dns_receive(body),
                            _ => {}
                        }
                    }
                    TCP => tcp::receive(self, src, data),
                    _ => {}
                }
            }
            _ => {}
        }
    }

    fn icmp_receive(&mut self, src: u32, m: &[u8]) {
        if m.len() < 8 || checksum(m, 0) != 0 {
            return;
        }
        if m[0] == 8 && self.ip != 0 {
            // someone pings us: send the same thing back as a reply
            let length = m.len().min(MTU - IP);
            self.send_ip(src, ICMP, length, |p, _, _| {
                p.copy_from_slice(&m[..length]);
                p[0] = 0;
                put16(p, 2, 0);
                let sum = checksum(p, 0);
                put16(p, 2, sum);
            });
        } else if m[0] == 0 && get16(m, 4) == PING_ID && get16(m, 6) == self.ping.0 && self.ping.2 == 0 {
            self.ping.2 = now().wrapping_sub(self.ping.1) + 1;
        }
    }

    /// The network task's work every 10 ms.
    fn poll(&mut self) {
        for _ in 0..32 {
            let Some(frame) = self.card.as_ref().and_then(|c| c.receive()) else { break };
            self.receive(frame);
            if let Some(card) = self.card.as_mut() {
                card.received();
            }
        }
        if self.dhcp_state < 3 && (self.dhcp_state == 0 || now().wrapping_sub(self.dhcp_sent) > 3000) {
            self.dhcp_xid = self.dhcp_xid.wrapping_mul(1_103_515_245).wrapping_add(now() | 1);
            self.dhcp_state = 1;
            self.dhcp_send(1);
        }
        tcp::timers(self);
    }

    // ---- DNS: names to addresses --------------------------------------------------

    fn dns_send(&mut self, name: &[u8]) -> bool {
        let id = self.dns_id;
        self.send_udp(self.dns, DNS_PORT, 53, 12 + name.len() + 2 + 4, |p| {
            p[..12].copy_from_slice(&[0, 0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0]); // recursion please, 1 question
            put16(p, 0, id);
            let mut o = 12;
            for label in name.split(|&b| b == b'.') {
                p[o] = label.len() as u8;
                p[o + 1..o + 1 + label.len()].copy_from_slice(label);
                o += 1 + label.len();
            }
            p[o..o + 5].copy_from_slice(&[0, 0, 1, 0, 1]); // end of name, type A, class IN
        })
    }

    fn dns_receive(&mut self, m: &[u8]) {
        if m.len() < 12 || get16(m, 0) != self.dns_id || m[2] & 0x80 == 0 || self.dns_answer.is_some() {
            return;
        }
        // skips a name: labels, ending in 0 or a 2-byte pointer to another name
        let skip = |mut o: usize| -> usize {
            while o < m.len() {
                match m[o] {
                    0 => return o + 1,
                    b if b & 0xC0 == 0xC0 => return o + 2,
                    b => o += 1 + b as usize,
                }
            }
            m.len()
        };
        let mut o = 12;
        for _ in 0..get16(m, 4) {
            o = skip(o) + 4;
        }
        let mut found = 0;
        for _ in 0..get16(m, 6) {
            o = skip(o);
            if o + 10 > m.len() {
                break;
            }
            let length = get16(m, o + 8) as usize;
            if get16(m, o) == 1 && length == 4 && o + 14 <= m.len() {
                found = get32(m, o + 10);
                break;
            }
            o += 10 + length;
        }
        self.dns_answer = Some(found);
    }
}

// ---- for the rest of the kernel (src/net.h) -----------------------------------

extern "C" fn net_task() {
    loop {
        with(|net| net.poll());
        unsafe { c::task_sleep(10) };
    }
}

/// Finds a network card and starts the network task. 1 if there is a card.
#[no_mangle]
pub unsafe extern "C" fn net_start(mac: *mut u8) -> i32 {
    let Some(card) = E1000::start() else { return 0 };
    core::ptr::copy_nonoverlapping(card.mac.as_ptr(), mac, 6);
    with(|net| net.card = Some(card));
    c::task_create(c"net".as_ptr(), net_task);
    1
}

#[repr(C)]
pub struct NetInfo {
    ip: u32,
    mask: u32,
    gateway: u32,
    dns: u32,
    mac: [u8; 6],
    card: u8,
    configured: u8,
}

#[no_mangle]
pub unsafe extern "C" fn net_info(out: *mut NetInfo) {
    with(|n| {
        out.write(NetInfo {
            ip: n.ip,
            mask: n.mask,
            gateway: n.gateway,
            dns: n.dns,
            mac: n.mac(),
            card: n.card.is_some() as u8,
            configured: (n.dhcp_state == 3) as u8,
        })
    });
}

fn parse_ip(text: &[u8]) -> Option<u32> {
    let mut parts = text.split(|&b| b == b'.');
    let mut ip = 0u32;
    for _ in 0..4 {
        let part = parts.next()?;
        if part.is_empty() || part.len() > 3 || !part.iter().all(u8::is_ascii_digit) {
            return None;
        }
        let value = part.iter().fold(0u32, |v, d| v * 10 + (d - b'0') as u32);
        if value > 255 {
            return None;
        }
        ip = ip << 8 | value;
    }
    if parts.next().is_some() { None } else { Some(ip) }
}

/// Looks up `name` (or reads it as a dotted address). 0 and *out set, -1 if
/// the name doesn't exist, -2 if there is no network or no answer.
#[no_mangle]
pub unsafe extern "C" fn net_resolve(name: *const u8, length: u32, out: *mut u32) -> i32 {
    let name = core::slice::from_raw_parts(name, length as usize);
    if let Some(ip) = parse_ip(name) {
        *out = ip;
        return 0;
    }
    let valid = !name.is_empty() && name.len() < 250
        && name.split(|&b| b == b'.').all(|l| !l.is_empty() && l.len() < 64)
        && name.iter().all(|&b| b.is_ascii_alphanumeric() || b == b'-' || b == b'.');
    if !valid {
        return -1;
    }
    // one question at a time
    if wait_for(5000, |n| (!n.dns_busy && n.dhcp_state == 3).then(|| n.dns_busy = true)).is_none() {
        return -2;
    }
    let mut answer = None;
    for _ in 0..3 {
        with(|n| {
            n.dns_id = n.dns_id.wrapping_add(now() as u16 | 1);
            n.dns_answer = None;
            if !n.dns_send(name) {
                n.dns_send(name); // the first may only have found the router's address
            }
        });
        answer = wait_for(1500, |n| n.dns_answer);
        if answer.is_some() {
            break;
        }
    }
    with(|n| n.dns_busy = false);
    match answer {
        Some(0) => -1,
        Some(ip) => {
            *out = ip;
            0
        }
        None => -2,
    }
}

/// Pings `ip` once; the round trip in ms, or -1 if no reply came in time.
#[no_mangle]
pub extern "C" fn net_ping(ip: u32, sequence: u32, timeout_ms: u32) -> i32 {
    let mut sent = false;
    let started = now();
    let rtt = wait_for(timeout_ms, |n| {
        if n.dhcp_state != 3 {
            return None;
        }
        if !sent {
            n.ping = (sequence as u16, now(), 0);
            sent = n.send_ping(ip, sequence as u16);
            if !sent && now().wrapping_sub(started) > 1000 {
                return Some(0); // nobody answers for that address
            }
            return None;
        }
        (n.ping.0 == sequence as u16 && n.ping.2 != 0).then(|| n.ping.2)
    });
    match rtt {
        Some(t) if t > 0 => (t - 1) as i32,
        _ => -1,
    }
}
