//! Pipes: one-way byte streams between programs and the shell (src/pipe.h).
//!
//! Writers wait while a pipe is full and readers while it is empty. Readers
//! see the end once every writer has closed it; writes fail once every reader
//! has. A pipe with limit 0 grows instead of filling up (for pipes the shell
//! reads, so a pipeline can never stall on it).
//!
//! These functions sleep (task_block) while other tasks change the same
//! pipe, so they work through a raw `*mut Pipe` and never hold a `&mut`
//! across a sleep: with `&mut`, the compiler could assume nobody else
//! changes the pipe and keep stale copies of its fields.
use crate::c::{self, NoInterrupts, Task};
use core::ffi::c_void;
use core::ptr::{self, null_mut};

const MAX_WAITERS: usize = 8; // every program plus the shell

pub struct Pipe {
    data: *mut u8,
    start: u32,
    count: u32,
    capacity: u32,
    limit: u32,
    readers: u8,
    writers: u8,
    failed: bool,
    waiters: [*mut Task; MAX_WAITERS],
}

unsafe fn make(capacity: u32, limit: u32) -> *mut Pipe {
    let p = c::kmalloc(core::mem::size_of::<Pipe>()) as *mut Pipe;
    let data = c::kmalloc(capacity.max(1) as usize) as *mut u8;
    if p.is_null() || data.is_null() {
        c::kfree(p as *mut c_void);
        c::kfree(data as *mut c_void);
        return null_mut();
    }
    p.write(Pipe {
        data,
        start: 0,
        count: 0,
        capacity,
        limit,
        readers: 0,
        writers: 0,
        failed: false,
        waiters: [null_mut(); MAX_WAITERS],
    });
    p
}

#[no_mangle]
pub unsafe extern "C" fn pipe_new(limit: u32) -> *mut Pipe {
    make(if limit != 0 { limit } else { 256 }, limit)
}

/// A finished pipe holding `data`: what `< file` reads from.
#[no_mangle]
pub unsafe extern "C" fn pipe_from(data: *const u8, length: u32) -> *mut Pipe {
    let p = make(length, length);
    if !p.is_null() {
        ptr::copy_nonoverlapping(data, (*p).data, length as usize);
        (*p).count = length;
    }
    p
}

/// Wakes everyone waiting: each checks again whether it can go on.
unsafe fn wake(p: *mut Pipe) {
    for waiter in (*p).waiters.iter_mut() {
        if !waiter.is_null() {
            c::task_unblock(*waiter);
            *waiter = null_mut();
        }
    }
}

/// Sleeps until the pipe changes. Interrupts must be off.
unsafe fn wait(p: *mut Pipe) {
    let me = c::task_current();
    let waiters = &mut (*p).waiters;
    if !waiters.contains(&me) {
        if let Some(free) = waiters.iter_mut().find(|w| w.is_null()) {
            *free = me;
        }
    }
    c::task_block();
}

/// A task that died while waiting.
#[no_mangle]
pub unsafe extern "C" fn pipe_forget(p: *mut Pipe, task: *mut Task) {
    if !p.is_null() {
        for waiter in (*p).waiters.iter_mut() {
            if *waiter == task {
                *waiter = null_mut();
            }
        }
    }
}

#[no_mangle]
pub unsafe extern "C" fn pipe_open(p: *mut Pipe, writer: i32) {
    let _guard = NoInterrupts::new();
    if writer != 0 {
        (*p).writers += 1;
    } else {
        (*p).readers += 1;
    }
}

/// Freed once nobody reads or writes it.
#[no_mangle]
pub unsafe extern "C" fn pipe_close(p: *mut Pipe, writer: i32) {
    if p.is_null() {
        return;
    }
    let unused = {
        let _guard = NoInterrupts::new();
        if writer != 0 {
            (*p).writers -= 1;
        } else {
            (*p).readers -= 1;
        }
        wake(p);
        (*p).readers == 0 && (*p).writers == 0
    };
    if unused {
        c::kfree((*p).data as *mut c_void);
        c::kfree(p as *mut c_void);
    }
}

/// 1 if a growing pipe ran out of memory and dropped output.
#[no_mangle]
pub unsafe extern "C" fn pipe_failed(p: *const Pipe) -> i32 {
    (*p).failed as i32
}

/// Adds what fits now; returns how much was taken.
unsafe fn put(p: *mut Pipe, data: *const u8, length: u32) -> u32 {
    let p = &mut *p; // safe here: put never sleeps
    let length = if p.limit != 0 { length.min(p.limit - p.count) } else { length };
    if p.start + p.count + length > p.capacity {
        ptr::copy(p.data.add(p.start as usize), p.data, p.count as usize); // to the front
        p.start = 0;
    }
    if p.count + length > p.capacity {
        let mut capacity = p.capacity;
        while capacity < p.count + length {
            capacity *= 2;
        }
        let grown = c::kmalloc(capacity as usize) as *mut u8;
        if grown.is_null() {
            p.failed = true;
            return length; // dropped, so the writer never stalls
        }
        ptr::copy_nonoverlapping(p.data, grown, p.count as usize);
        c::kfree(p.data as *mut c_void);
        p.data = grown;
        p.capacity = capacity;
    }
    ptr::copy_nonoverlapping(data, p.data.add((p.start + p.count) as usize), length as usize);
    p.count += length;
    length
}

/// Writes everything, waiting while the pipe is full. -1 once nobody reads.
#[no_mangle]
pub unsafe extern "C" fn pipe_write(p: *mut Pipe, mut data: *const u8, mut length: u32) -> i32 {
    let _guard = NoInterrupts::new();
    let written = length as i32;
    while length > 0 {
        if (*p).readers == 0 {
            return -1;
        }
        let n = put(p, data, length);
        if n > 0 {
            data = data.add(n as usize);
            length -= n;
            wake(p);
        } else {
            wait(p);
        }
    }
    written
}

/// Reads what is there, waiting while it is empty. 0 at the end.
#[no_mangle]
pub unsafe extern "C" fn pipe_read(p: *mut Pipe, buffer: *mut u8, capacity: u32) -> i32 {
    let _guard = NoInterrupts::new();
    while (*p).count == 0 && (*p).writers > 0 {
        wait(p);
    }
    let n = (*p).count.min(capacity);
    ptr::copy_nonoverlapping((*p).data.add((*p).start as usize), buffer, n as usize);
    (*p).start += n;
    (*p).count -= n;
    if (*p).count == 0 {
        (*p).start = 0;
    }
    if n > 0 {
        wake(p);
    }
    n as i32
}
