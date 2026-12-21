//! The filesystem (src/fs.h): an in-memory tree of folders and files that
//! store.c saves to disk as one block.
//!
//! C code walks the tree itself (names, sizes, children), so `Node` keeps
//! the exact layout of `struct fs_node`, and the tree stays a set of raw
//! pointers. Every change runs with interrupts off, so the autosave task
//! never sees a half-updated tree; the operations are short and touch
//! memory only.
use crate::c::{self, NoInterrupts};
use core::ffi::{c_char, c_void};
use core::ptr::{self, addr_of_mut, null_mut};

const NAME_MAX: usize = 32;
const PATH_MAX: usize = 256;

const OK: i32 = 0;
const NOT_FOUND: i32 = 1;
const EXISTS: i32 = 2;
const NOT_DIR: i32 = 3;
const IS_DIR: i32 = 4;
const NOT_EMPTY: i32 = 5;
const BAD_NAME: i32 = 6;
const NO_MEMORY: i32 = 7;
const BUSY: i32 = 8;
const INTO_ITSELF: i32 = 9;
const OPEN: i32 = 10;

/// `struct fs_node`, field for field.
#[repr(C)]
pub struct Node {
    pub name: [u8; NAME_MAX], // NUL-terminated
    pub is_dir: i32,
    parent: *mut Node,
    pub children: *mut Node, // folders: first child, sorted by name
    pub next: *mut Node,     // next sibling
    pub data: *mut u8,       // files: contents (not NUL-terminated)
    pub size: u32,
    capacity: u32,
    opens: u16, // open handles in programs: can't be removed
    keeps: u16, // shells with it as their folder
}

impl Node {
    const EMPTY: Node = Node {
        name: [0; NAME_MAX],
        is_dir: 0,
        parent: null_mut(),
        children: null_mut(),
        next: null_mut(),
        data: null_mut(),
        size: 0,
        capacity: 0,
        opens: 0,
        keeps: 0,
    };
}

static mut ROOT: Node = Node::EMPTY;
static mut CHANGES: u32 = 0; // bumped by every successful change

fn root() -> *mut Node {
    addr_of_mut!(ROOT)
}

unsafe fn changed() {
    let p = addr_of_mut!(CHANGES);
    p.write_volatile(p.read_volatile().wrapping_add(1));
}

const MESSAGES: [&core::ffi::CStr; 12] = [
    c"ok",
    c"no such file or folder",
    c"already exists",
    c"not a folder",
    c"is a folder",
    c"folder is not empty",
    c"invalid name",
    c"out of memory",
    c"in use as the current folder",
    c"cannot move a folder into itself",
    c"open in a program",
    c"too many open files",
];

#[no_mangle]
pub extern "C" fn fs_error(result: i32) -> *const c_char {
    match MESSAGES.get(result as usize) {
        Some(m) if result >= 0 => m.as_ptr(),
        _ => c"unknown error".as_ptr(),
    }
}

#[no_mangle]
pub extern "C" fn fs_root() -> *mut Node {
    root()
}

// ---- small helpers ----------------------------------------------------------

/// The bytes of a C string, without its NUL.
unsafe fn cstr<'a>(p: *const c_char) -> &'a [u8] {
    let mut n = 0;
    while *p.add(n) != 0 {
        n += 1;
    }
    core::slice::from_raw_parts(p as *const u8, n)
}

unsafe fn name_of<'a>(node: *const Node) -> &'a [u8] {
    let name = &(*node).name;
    &name[..name.iter().position(|&b| b == 0).unwrap_or(NAME_MAX)]
}

/// Copies `src` into a C buffer of `size` bytes, always ending it with NUL.
unsafe fn copy_out(out: *mut u8, size: usize, src: &[u8]) {
    if size == 0 {
        return;
    }
    let n = src.len().min(size - 1);
    ptr::copy_nonoverlapping(src.as_ptr(), out, n);
    *out.add(n) = 0;
}

fn name_array(name: &[u8]) -> [u8; NAME_MAX] {
    let mut a = [0u8; NAME_MAX];
    let n = name.len().min(NAME_MAX - 1);
    a[..n].copy_from_slice(&name[..n]);
    a
}

// ---- tree helpers -----------------------------------------------------------

unsafe fn find_child(dir: *const Node, name: &[u8]) -> *mut Node {
    let mut c = (*dir).children;
    while !c.is_null() {
        if name_of(c) == name {
            return c;
        }
        c = (*c).next;
    }
    null_mut()
}

unsafe fn attach(dir: *mut Node, node: *mut Node) {
    let mut link = addr_of_mut!((*dir).children);
    while !(*link).is_null() && name_of(*link) < name_of(node) {
        link = addr_of_mut!((**link).next);
    }
    (*node).next = *link;
    *link = node;
    (*node).parent = dir;
}

unsafe fn detach(node: *mut Node) {
    let mut link = addr_of_mut!((*(*node).parent).children);
    while *link != node {
        link = addr_of_mut!((**link).next);
    }
    *link = (*node).next;
    (*node).next = null_mut();
    (*node).parent = null_mut();
}

unsafe fn destroy(node: *mut Node) {
    while !(*node).children.is_null() {
        let child = (*node).children;
        (*node).children = (*child).next;
        destroy(child);
    }
    c::kfree((*node).data as *mut c_void);
    c::kfree(node as *mut c_void);
}

/// Frees every child of `dir`.
unsafe fn destroy_children(dir: *mut Node) {
    while !(*dir).children.is_null() {
        let child = (*dir).children;
        (*dir).children = (*child).next;
        destroy(child);
    }
}

unsafe fn new_node(name: &[u8], is_dir: bool) -> *mut Node {
    let node = c::kmalloc(core::mem::size_of::<Node>()) as *mut Node;
    if !node.is_null() {
        node.write(Node { name: name_array(name), is_dir: is_dir as i32, ..Node::EMPTY });
    }
    node
}

unsafe fn is_ancestor(maybe: *const Node, mut node: *const Node) -> bool {
    while !node.is_null() {
        if node == maybe {
            return true;
        }
        node = (*node).parent;
    }
    false
}

fn valid_name(name: &[u8]) -> bool {
    !name.is_empty() && name.len() < NAME_MAX && name != b"." && name != b".." && name.iter().all(|&c| c != b'/' && c >= b' ' && c != b'>')
}

/// True if `test` holds for `node` or anything below it.
unsafe fn any_below(node: *const Node, test: unsafe fn(*const Node) -> bool) -> bool {
    if test(node) {
        return true;
    }
    let mut c = (*node).children;
    while !c.is_null() {
        if any_below(c, test) {
            return true;
        }
        c = (*c).next;
    }
    false
}

// ---- paths ------------------------------------------------------------------

/// Paths may be absolute ("/home/a") or relative to `cwd` ("../a").
unsafe fn lookup(cwd: *mut Node, path: &[u8]) -> *mut Node {
    let mut node = if path.first() == Some(&b'/') || cwd.is_null() { root() } else { cwd };
    for part in path.split(|&c| c == b'/') {
        if part.is_empty() {
            continue;
        }
        if part.len() >= NAME_MAX || (*node).is_dir == 0 {
            return null_mut();
        }
        if part == b"." {
            continue;
        }
        if part == b".." {
            if !(*node).parent.is_null() {
                node = (*node).parent;
            }
            continue;
        }
        node = find_child(node, part);
        if node.is_null() {
            return null_mut();
        }
    }
    node
}

/// Splits "a/b/c" into the folder for "a/b" and the name "c".
unsafe fn resolve_parent(cwd: *mut Node, path: &[u8], parent: &mut *mut Node, name: &mut [u8; NAME_MAX]) -> i32 {
    let mut length = path.len();
    while length > 1 && path[length - 1] == b'/' {
        length -= 1;
    }
    let slash = path[..length].iter().rposition(|&c| c == b'/').map_or(0, |i| i + 1);
    if length - slash >= NAME_MAX || length == slash || slash >= PATH_MAX {
        return BAD_NAME;
    }
    *name = name_array(&path[slash..length]);
    *parent = if slash == 0 {
        if cwd.is_null() { root() } else { cwd }
    } else {
        lookup(cwd, &path[..slash])
    };
    if parent.is_null() {
        return NOT_FOUND;
    }
    if (**parent).is_dir == 0 {
        return NOT_DIR;
    }
    if valid_name(&path[slash..length]) { OK } else { BAD_NAME }
}

/// Where `to` points: into an existing folder, or a new name.
unsafe fn destination(cwd: *mut Node, to: &[u8], source_name: &[u8], parent: &mut *mut Node, name: &mut [u8; NAME_MAX]) -> i32 {
    let target = lookup(cwd, to);
    if !target.is_null() && (*target).is_dir != 0 {
        *parent = target;
        *name = name_array(source_name);
        return if find_child(target, source_name).is_null() { OK } else { EXISTS };
    }
    if !target.is_null() {
        return EXISTS;
    }
    resolve_parent(cwd, to, parent, name)
}

#[no_mangle]
pub unsafe extern "C" fn fs_lookup(cwd: *mut Node, path: *const c_char) -> *mut Node {
    lookup(cwd, cstr(path))
}

#[no_mangle]
pub unsafe extern "C" fn fs_path(node: *const Node, out: *mut c_char, size: usize) {
    let out = out as *mut u8;
    if node == root() as *const Node || (*node).parent.is_null() {
        return copy_out(out, size, b"/");
    }
    // Build from the end of a scratch buffer back towards its start.
    let mut scratch = [0u8; PATH_MAX];
    let mut at = PATH_MAX;
    let mut n = node;
    while !n.is_null() && !(*n).parent.is_null() {
        let name = name_of(n);
        if name.len() + 1 > at {
            break;
        }
        at -= name.len();
        scratch[at..at + name.len()].copy_from_slice(name);
        at -= 1;
        scratch[at] = b'/';
        n = (*n).parent;
    }
    copy_out(out, size, &scratch[at..]);
}

// ---- operations -------------------------------------------------------------

unsafe fn create(cwd: *mut Node, path: &[u8], is_dir: bool, created: *mut *mut Node) -> i32 {
    let mut parent = null_mut();
    let mut name = [0u8; NAME_MAX];
    let result = resolve_parent(cwd, path, &mut parent, &mut name);
    if result != OK {
        return result;
    }
    let name = &name[..name.iter().position(|&b| b == 0).unwrap_or(NAME_MAX)];
    if !find_child(parent, name).is_null() {
        return EXISTS;
    }
    let node = new_node(name, is_dir);
    if node.is_null() {
        return NO_MEMORY;
    }
    attach(parent, node);
    if !created.is_null() {
        *created = node;
    }
    OK
}

unsafe fn remove(cwd: *mut Node, path: &[u8], recursive: bool) -> i32 {
    let node = lookup(cwd, path);
    if node.is_null() {
        return NOT_FOUND;
    }
    // The current folders and their ancestors must not disappear.
    if node == root() || (!cwd.is_null() && is_ancestor(node, cwd)) || any_below(node, |n| (*n).keeps != 0) {
        return BUSY;
    }
    if (*node).is_dir != 0 && !(*node).children.is_null() && !recursive {
        return NOT_EMPTY;
    }
    if any_below(node, |n| (*n).opens != 0) {
        return OPEN;
    }
    detach(node);
    destroy(node);
    OK
}

unsafe fn move_node(cwd: *mut Node, from: &[u8], to: &[u8]) -> i32 {
    let node = lookup(cwd, from);
    if node.is_null() {
        return NOT_FOUND;
    }
    if node == root() {
        return BUSY;
    }
    let mut parent = null_mut();
    let mut name = [0u8; NAME_MAX];
    let result = destination(cwd, to, name_of(node), &mut parent, &mut name);
    if result != OK {
        return result;
    }
    if (*node).is_dir != 0 && is_ancestor(node, parent) {
        return INTO_ITSELF;
    }
    detach(node);
    (*node).name = name;
    attach(parent, node);
    OK
}

unsafe fn copy(cwd: *mut Node, from: &[u8], to: &[u8]) -> i32 {
    let source = lookup(cwd, from);
    if source.is_null() {
        return NOT_FOUND;
    }
    if (*source).is_dir != 0 {
        return IS_DIR;
    }
    let mut parent = null_mut();
    let mut name = [0u8; NAME_MAX];
    let result = destination(cwd, to, name_of(source), &mut parent, &mut name);
    if result != OK {
        return result;
    }
    let node = new_node(&name[..name.iter().position(|&b| b == 0).unwrap_or(NAME_MAX)], false);
    if node.is_null() {
        return NO_MEMORY;
    }
    if write_at(node, 0, (*source).data, (*source).size, true) != OK {
        c::kfree(node as *mut c_void);
        return NO_MEMORY;
    }
    attach(parent, node);
    OK
}

/// Writes at `at`. With `truncate` the file ends after the new data;
/// otherwise it keeps anything beyond it. A gap fills with zeros.
unsafe fn write_at(file: *mut Node, at: u32, data: *const u8, length: u32, truncate: bool) -> i32 {
    let f = &mut *file;
    if f.is_dir != 0 {
        return IS_DIR;
    }
    let end = match at.checked_add(length) {
        Some(end) if end <= 0x1000_0000 => end,
        _ => return NO_MEMORY,
    };
    let keep = if truncate && at < f.size { at } else { f.size };
    if end > f.capacity {
        let mut capacity = if f.capacity != 0 { f.capacity } else { 64 };
        while capacity < end {
            capacity *= 2;
        }
        let grown = c::kmalloc(capacity as usize) as *mut u8;
        if grown.is_null() {
            return NO_MEMORY;
        }
        if keep != 0 {
            ptr::copy_nonoverlapping(f.data, grown, keep as usize);
        }
        c::kfree(f.data as *mut c_void);
        f.data = grown;
        f.capacity = capacity;
    }
    if at > keep {
        ptr::write_bytes(f.data.add(keep as usize), 0, (at - keep) as usize);
    }
    if length != 0 {
        ptr::copy(data, f.data.add(at as usize), length as usize);
    }
    if truncate || end > f.size {
        f.size = end;
    }
    OK
}

/// Runs `op` with interrupts off and counts it as a change if it worked.
fn locked(op: impl FnOnce() -> i32) -> i32 {
    let _guard = NoInterrupts::new();
    let result = op();
    if result == OK {
        unsafe { changed() };
    }
    result
}

#[no_mangle]
pub unsafe extern "C" fn fs_create(cwd: *mut Node, path: *const c_char, is_dir: i32, created: *mut *mut Node) -> i32 {
    locked(|| create(cwd, cstr(path), is_dir != 0, created))
}

#[no_mangle]
pub unsafe extern "C" fn fs_remove(cwd: *mut Node, path: *const c_char, recursive: i32) -> i32 {
    locked(|| remove(cwd, cstr(path), recursive != 0))
}

#[no_mangle]
pub unsafe extern "C" fn fs_move(cwd: *mut Node, from: *const c_char, to: *const c_char) -> i32 {
    locked(|| move_node(cwd, cstr(from), cstr(to)))
}

#[no_mangle]
pub unsafe extern "C" fn fs_copy(cwd: *mut Node, from: *const c_char, to: *const c_char) -> i32 {
    locked(|| copy(cwd, cstr(from), cstr(to)))
}

#[no_mangle]
pub unsafe extern "C" fn fs_write(file: *mut Node, data: *const c_char, length: u32, append: i32) -> i32 {
    locked(|| write_at(file, if append != 0 { (*file).size } else { 0 }, data as *const u8, length, append == 0))
}

#[no_mangle]
pub unsafe extern "C" fn fs_write_at(file: *mut Node, at: u32, data: *const c_char, length: u32) -> i32 {
    locked(|| write_at(file, at, data as *const u8, length, false))
}

#[no_mangle]
pub unsafe extern "C" fn fs_read_at(file: *const Node, at: u32, out: *mut c_char, length: u32) -> u32 {
    let _guard = NoInterrupts::new();
    let n = (*file).size.saturating_sub(at).min(length);
    if n != 0 {
        ptr::copy_nonoverlapping((*file).data.add(at as usize), out as *mut u8, n as usize);
    }
    n
}

/// Each shell keeps its current folder: it and its ancestors stay.
#[no_mangle]
pub unsafe extern "C" fn fs_keep(old_dir: *mut Node, new_dir: *mut Node) {
    let _guard = NoInterrupts::new();
    if !old_dir.is_null() {
        (*old_dir).keeps -= 1;
    }
    if !new_dir.is_null() {
        (*new_dir).keeps += 1;
    }
}

#[no_mangle]
pub unsafe extern "C" fn fs_usage(node: *const Node, files: *mut u32, dirs: *mut u32, bytes: *mut u32) {
    if (*node).is_dir != 0 {
        *dirs += 1;
        let mut c = (*node).children;
        while !c.is_null() {
            fs_usage(c, files, dirs, bytes);
            c = (*c).next;
        }
    } else {
        *files += 1;
        *bytes += (*node).size;
    }
}

#[no_mangle]
pub extern "C" fn fs_change_count() -> u32 {
    unsafe { addr_of_mut!(CHANGES).read_volatile() }
}

// ---- saving and loading -----------------------------------------------------
// Format: a sequence of records. 'F' name-length name size (4 bytes, little
// endian) data for a file; 'D' name-length name, then its children, then
// 'E' for a folder. The root's children are written, then a final 'E'.

struct Writer {
    data: *mut u8,
    length: u32,
    capacity: u32,
    failed: bool,
}

impl Writer {
    unsafe fn put(&mut self, bytes: &[u8]) {
        let n = bytes.len() as u32;
        if self.failed {
            return;
        }
        if self.length + n > self.capacity {
            let mut capacity = if self.capacity != 0 { self.capacity } else { 4096 };
            while capacity < self.length + n {
                capacity *= 2;
            }
            let grown = c::kmalloc(capacity as usize) as *mut u8;
            if grown.is_null() {
                self.failed = true;
                return;
            }
            if self.length != 0 {
                ptr::copy_nonoverlapping(self.data, grown, self.length as usize);
            }
            c::kfree(self.data as *mut c_void);
            self.data = grown;
            self.capacity = capacity;
        }
        if n != 0 {
            ptr::copy_nonoverlapping(bytes.as_ptr(), self.data.add(self.length as usize), n as usize);
        }
        self.length += n;
    }

    unsafe fn children(&mut self, dir: *const Node) {
        let mut c = (*dir).children;
        while !c.is_null() {
            let name = name_of(c);
            self.put(&[if (*c).is_dir != 0 { b'D' } else { b'F' }, name.len() as u8]);
            self.put(name);
            if (*c).is_dir != 0 {
                self.children(c);
            } else {
                self.put(&(*c).size.to_le_bytes());
                if (*c).size != 0 {
                    self.put(core::slice::from_raw_parts((*c).data, (*c).size as usize));
                }
            }
            c = (*c).next;
        }
        self.put(b"E");
    }
}

/// The whole tree as one block in `*data` (free it with kfree), and the
/// change count it captured.
#[no_mangle]
pub unsafe extern "C" fn fs_serialize(data: *mut *mut c_char, length: *mut u32, change_count: *mut u32) -> i32 {
    let mut w = Writer { data: null_mut(), length: 0, capacity: 0, failed: false };
    {
        let _guard = NoInterrupts::new();
        *change_count = fs_change_count();
        w.children(root());
    }
    if w.failed {
        c::kfree(w.data as *mut c_void);
        return NO_MEMORY;
    }
    *data = w.data as *mut c_char;
    *length = w.length;
    OK
}

/// Takes `n` bytes off the front of `r`.
fn take<'a>(r: &mut &'a [u8], n: usize) -> Option<&'a [u8]> {
    if n > r.len() {
        return None;
    }
    let (head, rest) = r.split_at(n);
    *r = rest;
    Some(head)
}

unsafe fn read_children(r: &mut &[u8], dir: *mut Node, depth: u32) -> Option<()> {
    if depth > 64 {
        return None;
    }
    loop {
        let kind = take(r, 1)?[0];
        if kind == b'E' {
            return Some(());
        }
        if kind != b'D' && kind != b'F' {
            return None;
        }
        let name_length = take(r, 1)?[0] as usize;
        let name = take(r, name_length)?;
        if !valid_name(name) || !find_child(dir, name).is_null() {
            return None;
        }
        let node = new_node(name, kind == b'D');
        if node.is_null() {
            return None;
        }
        attach(dir, node);
        if kind == b'D' {
            read_children(r, node, depth + 1)?;
        } else {
            let size = take(r, 4)?;
            let size = u32::from_le_bytes([size[0], size[1], size[2], size[3]]);
            let contents = take(r, size as usize)?;
            if write_at(node, 0, contents.as_ptr(), size, true) != OK {
                return None;
            }
        }
    }
}

/// Replaces the tree with the saved one, only if all of it is valid.
#[no_mangle]
pub unsafe extern "C" fn fs_deserialize(data: *const c_char, length: u32) -> i32 {
    let mut staging = Node { is_dir: 1, ..Node::EMPTY };
    let staging_ptr = addr_of_mut!(staging);
    let mut r = core::slice::from_raw_parts(data as *const u8, length as usize);
    let ok = read_children(&mut r, staging_ptr, 0).is_some();
    let _guard = NoInterrupts::new();
    if ok {
        destroy_children(root());
        (*root()).children = staging.children;
        let mut c = staging.children;
        while !c.is_null() {
            (*c).parent = root();
            c = (*c).next;
        }
    } else {
        destroy_children(staging_ptr);
    }
    ok as i32
}

// ---- the first tree ---------------------------------------------------------

unsafe fn add_file(path: &core::ffi::CStr, text: &str) {
    let mut file = null_mut();
    if fs_create(null_mut(), path.as_ptr(), 0, &mut file) == OK {
        fs_write(file, text.as_ptr() as *const c_char, text.len() as u32, 0);
    }
}

#[no_mangle]
pub unsafe extern "C" fn fs_init() {
    (*root()).is_dir = 1;
    for dir in [c"/home", c"/etc", c"/tmp"] {
        fs_create(null_mut(), dir.as_ptr(), 1, null_mut());
    }
    add_file(c"/etc/motd", "Welcome to Yiadom OS. Your files are saved to disk.\n");
    add_file(c"/etc/version", "Yiadom OS 0.3\n");
    add_file(
        c"/etc/startup",
        "# Yiadom OS runs these commands at every boot (like: sh /etc/startup).\n\
         # Edit with: vi /etc/startup. For example:\n\
         # set name friend\n\
         # echo Hello, $name!\n",
    );
    add_file(
        c"/home/readme.txt",
        "Try these:\n\
         \x20 ls /            list the top folder\n\
         \x20 echo hi > a.txt  save output to a file\n\
         \x20 cat a.txt        show a file\n\
         \x20 calc (2+3)*7     do some arithmetic\n\
         \x20 date             read the real-time clock\n\
         Up and Down recall commands. Tab completes names.\n",
    );
}
