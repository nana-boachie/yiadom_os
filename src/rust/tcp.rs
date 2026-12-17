//! TCP, the client side: programs connect to servers, send and receive a
//! reliable stream of bytes, and close.
//!
//! Every byte has a sequence number. We keep what we sent until the other
//! side acknowledges it, and send it again (go-back-N) if no acknowledgement
//! comes in time, waiting twice as long each time. What arrives in order goes
//! into a receive buffer whose free space we advertise as our window, so a
//! fast sender never overruns a slow reader. Out-of-order data is dropped;
//! the sender will send it again.
use crate::c;
use crate::net::{self, get16, get32, put16, put32, Net, HEADERS, MTU};
use core::ffi::c_void;
use core::ptr::null_mut;

const CONNECTIONS: usize = 8;
const SEND_SIZE: usize = 4096;
const RECEIVE_SIZE: usize = 16384;
const HEADER: usize = 20;

const FIN: u8 = 1;
const SYN: u8 = 2;
const RST: u8 = 4;
const PSH: u8 = 8;
const ACK: u8 = 16;

#[derive(Clone, Copy, PartialEq)]
enum State {
    SynSent,
    Established,
    FinWait1, // we closed; our FIN isn't acknowledged yet
    FinWait2, // ... it is; waiting for theirs
    Closing,  // both closed at once
    CloseWait, // they closed; we may still send
    LastAck,
    TimeWait,
    Closed,
}

pub struct Conn {
    state: State,
    owner: u32,       // the program's pid; 0 once it has let go
    error: i32,       // -1 refused or reset, -2 timed out
    local_port: u16,
    remote_ip: u32,
    remote_port: u16,
    iss: u32,         // our first sequence number
    snd_una: u32,     // oldest byte not yet acknowledged
    snd_nxt: u32,     // next byte to send
    snd_wnd: u32,     // how much they can take
    mss: u32,         // the biggest segment they take
    rcv_nxt: u32,     // next byte we expect
    fin_wanted: bool, // the program closed: send FIN after the data
    fin_sent: bool,
    fin_received: bool,
    last_sent: u32,   // when the oldest unacknowledged segment went
    timeout: u32,     // how long to wait for an acknowledgement
    retries: u32,
    send_length: usize, // bytes in `send`, from snd_una on
    receive_start: usize,
    receive_length: usize,
    send: [u8; SEND_SIZE],
    receive: [u8; RECEIVE_SIZE],
}

pub struct Table {
    conns: [*mut Conn; CONNECTIONS],
    next_port: u16,
}

impl Table {
    pub const fn new() -> Table {
        Table { conns: [null_mut(); CONNECTIONS], next_port: 0 }
    }
}

/// a - b on sequence numbers, which wrap around
fn diff(a: u32, b: u32) -> i32 {
    a.wrapping_sub(b) as i32
}

fn send_segment(net: &mut Net, c: &mut Conn, flags: u8, seq: u32, from: usize, length: usize) -> bool {
    let options = if flags & SYN != 0 { 4 } else { 0 };
    let window = (RECEIVE_SIZE - c.receive_length).min(0xFFFF) as u16;
    let (src_port, dst_port, ack) = (c.local_port, c.remote_port, c.rcv_nxt);
    let data = &c.send[from..from + length];
    net.send_ip(c.remote_ip, net::TCP, HEADER + options + length, |p, src, dst| {
        put16(p, 0, src_port);
        put16(p, 2, dst_port);
        put32(p, 4, seq);
        put32(p, 8, if flags & ACK != 0 { ack } else { 0 });
        p[12] = ((HEADER + options) / 4 << 4) as u8;
        p[13] = flags;
        put16(p, 14, window);
        put32(p, 16, 0); // checksum, urgent pointer
        if options > 0 {
            p[20..24].copy_from_slice(&[2, 4, (1460u16 >> 8) as u8, 1460u16 as u8]); // our MSS
        }
        p[HEADER + options..].copy_from_slice(data);
        let sum = net::checksum(p, net::pseudo_sum(src, dst, net::TCP, p.len()));
        put16(p, 16, sum);
    })
}

fn send_ack(net: &mut Net, c: &mut Conn) {
    let seq = c.snd_nxt;
    send_segment(net, c, ACK, seq, 0, 0);
}

/// Sends whatever the window allows: new data, then a FIN once closed.
fn output(net: &mut Net, c: &mut Conn) {
    if c.state == State::SynSent {
        if c.snd_nxt == c.iss && send_segment(net, c, SYN, c.iss, 0, 0) {
            c.snd_nxt = c.iss.wrapping_add(1);
            c.last_sent = net::now();
        }
        return;
    }
    if !matches!(c.state, State::Established | State::CloseWait | State::FinWait1 | State::LastAck | State::Closing) {
        return;
    }
    loop {
        let in_flight = c.snd_nxt.wrapping_sub(c.snd_una) as usize - c.fin_sent as usize;
        let unsent = c.send_length.saturating_sub(in_flight);
        let room = (c.snd_wnd as usize).saturating_sub(in_flight);
        let length = unsent.min(room).min(c.mss as usize).min(MTU - HEADERS - HEADER);
        if length == 0 || c.fin_sent {
            break;
        }
        let seq = c.snd_nxt;
        if !send_segment(net, c, ACK | PSH, seq, in_flight, length) {
            return; // no route yet: the retransmit timer tries again
        }
        if in_flight == 0 {
            c.last_sent = net::now();
        }
        c.snd_nxt = c.snd_nxt.wrapping_add(length as u32);
    }
    let all_sent = c.snd_nxt.wrapping_sub(c.snd_una) as usize >= c.send_length;
    if c.fin_wanted && !c.fin_sent && all_sent {
        let seq = c.snd_nxt;
        if send_segment(net, c, FIN | ACK, seq, 0, 0) {
            if c.snd_una == c.snd_nxt {
                c.last_sent = net::now();
            }
            c.snd_nxt = c.snd_nxt.wrapping_add(1);
            c.fin_sent = true;
            c.state = match c.state {
                State::Established => State::FinWait1,
                State::CloseWait => State::LastAck,
                s => s,
            };
        }
    }
}

/// A TCP segment from `src` arrived.
pub fn receive(net: &mut Net, src: u32, s: &[u8]) {
    if s.len() < HEADER {
        return;
    }
    let (src_port, dst_port, seq, ack) = (get16(s, 0), get16(s, 2), get32(s, 4), get32(s, 8));
    let (offset, flags, window) = ((s[12] >> 4) as usize * 4, s[13], get16(s, 14) as u32);
    if offset < HEADER || offset > s.len() {
        return;
    }
    let Some(&conn) = net.tcp.conns.iter().find(|&&c| {
        !c.is_null() && unsafe { (*c).local_port == dst_port && (*c).remote_port == src_port && (*c).remote_ip == src }
    }) else {
        return;
    };
    let c = unsafe { &mut *conn };
    let data = &s[offset..];

    if flags & RST != 0 {
        if c.state != State::SynSent || (flags & ACK != 0 && ack == c.snd_nxt) {
            c.error = -1;
            c.state = State::Closed;
        }
        return;
    }
    if c.state == State::SynSent {
        if flags & (SYN | ACK) == SYN | ACK && ack == c.snd_nxt {
            c.rcv_nxt = seq.wrapping_add(1);
            c.snd_una = ack;
            c.snd_wnd = window;
            c.mss = 536;
            let mut o = HEADER;
            while o < offset {
                match s[o] {
                    0 => break,
                    1 => o += 1,
                    kind => {
                        let length = (*s.get(o + 1).unwrap_or(&2) as usize).max(2);
                        if kind == 2 && length == 4 && o + 4 <= offset {
                            c.mss = get16(s, o + 2) as u32;
                        }
                        o += length;
                    }
                }
            }
            c.state = State::Established;
            c.retries = 0;
            c.timeout = 1000;
            send_ack(net, c);
        }
        return;
    }

    let mut answer = false;
    if flags & ACK != 0 {
        let acked = diff(ack, c.snd_una);
        if acked > 0 && diff(ack, c.snd_nxt) <= 0 {
            let fin_acked = c.fin_sent && ack == c.snd_nxt;
            let bytes = (acked as usize - fin_acked as usize).min(c.send_length);
            c.send.copy_within(bytes..c.send_length, 0);
            c.send_length -= bytes;
            c.snd_una = ack;
            c.last_sent = net::now();
            c.retries = 0;
            c.timeout = 1000;
            if fin_acked {
                c.state = match c.state {
                    State::FinWait1 => State::FinWait2,
                    State::Closing => State::TimeWait,
                    State::LastAck => State::Closed,
                    s => s,
                };
            }
        }
        if diff(ack, c.snd_una) >= 0 {
            c.snd_wnd = window;
        }
    }
    let mut taken = 0;
    if !data.is_empty() {
        answer = true;
        if seq == c.rcv_nxt && !c.fin_received {
            taken = data.len().min(RECEIVE_SIZE - c.receive_length);
            for (i, &b) in data[..taken].iter().enumerate() {
                c.receive[(c.receive_start + c.receive_length + i) % RECEIVE_SIZE] = b;
            }
            c.receive_length += taken;
            c.rcv_nxt = c.rcv_nxt.wrapping_add(taken as u32);
        }
    }
    if flags & FIN != 0 && !c.fin_received && seq.wrapping_add(data.len() as u32) == c.rcv_nxt && taken == data.len() {
        c.rcv_nxt = c.rcv_nxt.wrapping_add(1);
        c.fin_received = true;
        answer = true;
        c.state = match c.state {
            State::Established => State::CloseWait,
            State::FinWait1 => State::Closing,
            State::FinWait2 => {
                c.last_sent = net::now();
                State::TimeWait
            }
            s => s,
        };
    } else if flags & FIN != 0 {
        answer = true; // a FIN we've already seen, sent again: acknowledge it again
    }
    if answer {
        send_ack(net, c);
    }
    output(net, c);
}

/// Every 10 ms: send again what wasn't acknowledged in time, and free
/// connections that are finished and no longer held by a program.
pub fn timers(net: &mut Net) {
    for i in 0..CONNECTIONS {
        let conn = net.tcp.conns[i];
        if conn.is_null() {
            continue;
        }
        let c = unsafe { &mut *conn };
        let t = net::now();
        if c.state == State::TimeWait && t.wrapping_sub(c.last_sent) > 1000
            || c.state == State::FinWait2 && c.owner == 0 && t.wrapping_sub(c.last_sent) > 10_000
        {
            c.state = State::Closed; // done, or they never said goodbye
        }
        let waiting = c.snd_una != c.snd_nxt || (c.state == State::SynSent && c.snd_nxt == c.iss);
        if c.state != State::Closed && c.state != State::TimeWait && waiting && t.wrapping_sub(c.last_sent) >= c.timeout {
            c.retries += 1;
            // about 15 s to connect (1+2+4+8), about 40 s once connected
            if c.retries > if c.state == State::SynSent { 4 } else { 7 } {
                c.error = -2;
                c.state = State::Closed;
            } else {
                c.timeout = (c.timeout * 2).min(8000);
                c.last_sent = t;
                // go back to the oldest unacknowledged byte and send it all again
                c.snd_nxt = if c.state == State::SynSent { c.iss } else { c.snd_una };
                c.fin_sent = false;
                if c.state == State::FinWait1 {
                    c.state = State::Established;
                } else if matches!(c.state, State::LastAck | State::Closing) {
                    c.state = State::CloseWait;
                }
                output(net, c);
            }
        }
        if c.state == State::Closed && c.owner == 0 {
            unsafe { c::kfree(conn as *mut c_void) };
            net.tcp.conns[i] = null_mut();
        }
    }
}

// ---- system calls ---------------------------------------------------------------

/// The connection with this id belonging to `owner`.
fn find(net: &mut Net, owner: u32, id: u32) -> Option<&'static mut Conn> {
    let conn = *net.tcp.conns.get((id as usize).wrapping_sub(1))?;
    let c = unsafe { conn.as_mut()? };
    (c.owner == owner).then_some(c)
}

/// Connects to ip:port; a connection id (1-8), -1 refused, -2 timed out,
/// -3 no network, -4 too many connections or no memory.
#[no_mangle]
pub extern "C" fn tcp_connect(owner: u32, ip: u32, port: u32) -> i32 {
    if !net::wait_for(5000, |n| (n.ip != 0).then_some(())).is_some() {
        return -3;
    }
    let id = net::with(|n| {
        let slot = n.tcp.conns.iter().position(|c| c.is_null())?;
        let conn = unsafe { c::kmalloc(core::mem::size_of::<Conn>()) } as *mut Conn;
        if conn.is_null() {
            return None;
        }
        n.tcp.next_port = n.tcp.next_port.wrapping_add(1);
        let iss = net::now().wrapping_mul(2_654_435_761) ^ ip;
        unsafe {
            core::ptr::write_bytes(conn, 0, 1); // the buffers too
            let c = &mut *conn;
            (c.state, c.owner, c.local_port, c.remote_ip, c.remote_port) =
                (State::SynSent, owner, 49152 + n.tcp.next_port % 16000, ip, port as u16);
            (c.iss, c.snd_una, c.snd_nxt, c.mss, c.timeout) = (iss, iss, iss, 536, 1000);
            output(n, c);
        }
        n.tcp.conns[slot] = conn;
        Some(slot as i32 + 1)
    });
    let Some(id) = id else { return -4 };
    let result = net::wait_for(u32::MAX, |n| {
        let c = find(n, owner, id as u32)?;
        match c.state {
            State::SynSent => None,
            State::Closed => Some(c.error),
            _ => Some(id),
        }
    });
    match result {
        Some(id) if id > 0 => id,
        other => {
            tcp_close(owner, id as u32);
            other.unwrap_or(-2)
        }
    }
}

/// Sends all of data; its length, or -1 if the connection is gone.
#[no_mangle]
pub unsafe extern "C" fn tcp_send(owner: u32, id: u32, data: *const u8, length: u32) -> i32 {
    let data = core::slice::from_raw_parts(data, length as usize);
    let mut done = 0;
    while done < data.len() {
        let step = net::wait_for(u32::MAX, |n| {
            let c = find(n, owner, id)?;
            if c.fin_wanted || !matches!(c.state, State::Established | State::CloseWait) {
                return Some(None);
            }
            let room = SEND_SIZE - c.send_length;
            if room == 0 {
                return None; // wait for acknowledgements
            }
            let take = room.min(data.len() - done);
            c.send[c.send_length..c.send_length + take].copy_from_slice(&data[done..done + take]);
            c.send_length += take;
            output(n, c);
            Some(Some(take))
        });
        match step {
            Some(Some(take)) => done += take,
            _ => return -1,
        }
    }
    done as i32
}

/// Waits for data; how much was read, 0 once the other side has closed and
/// everything is read, -1 if the connection broke.
#[no_mangle]
pub unsafe extern "C" fn tcp_receive(owner: u32, id: u32, buffer: *mut u8, capacity: u32) -> i32 {
    let buffer = core::slice::from_raw_parts_mut(buffer, capacity as usize);
    net::wait_for(u32::MAX, |n| {
        let Some(c) = find(n, owner, id) else { return Some(-1) };
        if c.receive_length > 0 {
            let opened = c.receive_length == RECEIVE_SIZE;
            let take = c.receive_length.min(buffer.len());
            for (i, b) in buffer[..take].iter_mut().enumerate() {
                *b = c.receive[(c.receive_start + i) % RECEIVE_SIZE];
            }
            c.receive_start = (c.receive_start + take) % RECEIVE_SIZE;
            c.receive_length -= take;
            if opened || c.receive_length < RECEIVE_SIZE / 2 && take >= RECEIVE_SIZE / 4 {
                send_ack(n, c); // tell them there is room again
            }
            return Some(take as i32);
        }
        if c.fin_received {
            return Some(0);
        }
        if c.state == State::Closed {
            return Some(if c.error != 0 { -1 } else { 0 });
        }
        None
    })
    .unwrap_or(-1)
}

/// Lets go of a connection: it finishes sending, says goodbye and is freed.
#[no_mangle]
pub extern "C" fn tcp_close(owner: u32, id: u32) {
    net::with(|n| {
        if let Some(c) = find(n, owner, id) {
            c.owner = 0;
            if matches!(c.state, State::SynSent) {
                c.state = State::Closed;
            } else {
                c.fin_wanted = true;
                output(n, c);
            }
        }
    });
}

/// A program ended: let go of all its connections.
#[no_mangle]
pub extern "C" fn tcp_program_ended(owner: u32) {
    for id in 1..=CONNECTIONS as u32 {
        tcp_close(owner, id);
    }
}
