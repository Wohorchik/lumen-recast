//! runtime/restbl.h over lumen_core::restbl. Every pointer is what the header says it is. The table a function changes
//! is not also passed as the one it reads (romfs.c restbl_overlay parses the game's table twice for that).

use std::ffi::{CStr, c_char, c_int, c_void};
use std::ptr::null_mut;

use lumen_core::restbl::{self, Restbl};

use crate::guard;

type Member = unsafe extern "C" fn(name: *const c_char, data: *const u8, size: usize, ctx: *mut c_void);
type Note = unsafe extern "C" fn(key: *const c_char, was: u32, now: u32, ctx: *mut c_void);

unsafe extern "C" {
    fn malloc(n: usize) -> *mut c_void;
}

/// p[0..n), or nothing for NULL.
///
/// # Safety
/// p is NULL or readable for n bytes during 'a.
unsafe fn bytes<'a>(p: *const u8, n: usize) -> &'a [u8] {
    if p.is_null() { &[] } else { unsafe { std::slice::from_raw_parts(p, n) } }
}

/// # Safety
/// s is NUL-terminated and stays unchanged during 'a.
unsafe fn string<'a>(s: *const c_char) -> &'a [u8] {
    unsafe { CStr::from_ptr(s) }.to_bytes()
}

/// s and a NUL into buf[0..n), cut to fit.
///
/// # Safety
/// buf is writable for n bytes.
unsafe fn put_string(s: &[u8], buf: *mut c_char, n: usize) {
    let Some(room) = n.checked_sub(1) else { return };
    let len = s.len().min(room);
    unsafe {
        std::ptr::copy(s.as_ptr().cast(), buf, len);
        *buf.add(len) = 0;
    }
}

fn count(n: usize) -> c_int {
    c_int::try_from(n).unwrap_or(c_int::MAX)
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_parse(data: *const u8, n: usize) -> *mut Restbl {
    guard(null_mut(), || Restbl::parse(unsafe { bytes(data, n) }).map_or(null_mut(), |t| Box::into_raw(Box::new(t))))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_free(t: *mut Restbl) {
    if !t.is_null() {
        guard((), || drop(unsafe { Box::from_raw(t) }));
    }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_key(path: *const c_char, buf: *mut c_char, n: usize) -> *const c_char {
    guard((), || unsafe { put_string(restbl::key_of(string(path)), buf, n) });
    buf
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_get(t: *const Restbl, key: *const c_char, size: *mut u32) -> c_int {
    guard(0, || match unsafe { (*t).get(string(key)) } {
        Some(v) => {
            unsafe { *size = v };
            1
        }
        None => 0,
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_raise(t: *mut Restbl, key: *const c_char, size: u32) -> c_int {
    guard(0, || unsafe { &mut *t }.raise(unsafe { string(key) }, size).into())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_merge(t: *mut Restbl, base: *const Restbl, shipped: *const Restbl) -> c_int {
    guard(0, || count(unsafe { &mut *t }.merge(unsafe { &*base }, unsafe { &*shipped })))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_take(t: *mut Restbl, from: *const Restbl, keys: *const *const c_char, n: usize) -> c_int {
    guard(0, || {
        let keys = (0..n).map(|i| unsafe { string(*keys.add(i)) });
        count(unsafe { &mut *t }.take(unsafe { &*from }, keys))
    })
}

/// The caller frees the answer with free(), so it is the C runtime's memory.
#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_write(t: *const Restbl, n: *mut usize) -> *mut u8 {
    guard(null_mut(), || {
        let Some(table) = unsafe { &*t }.to_bytes() else { return null_mut() };
        unsafe {
            let out = malloc(table.len()).cast::<u8>();
            if !out.is_null() {
                std::ptr::copy_nonoverlapping(table.as_ptr(), out, table.len());
                *n = table.len();
            }
            out
        }
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_estimate(key: *const c_char, size: u64) -> u32 {
    guard(0, || restbl::estimate(unsafe { string(key) }, size))
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_grow(key: *const c_char, entry: u32, old: u64, new_size: u64, scaled: c_int) -> u32 {
    guard(entry, || restbl::grow(unsafe { string(key) }, entry, old, new_size, scaled != 0))
}

/// The names and data the callback gets are pointers into p, good for as long as p is.
#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_sarc_each(p: *const u8, n: usize, each: Member, ctx: *mut c_void) -> c_int {
    guard(0, || {
        let call = |name: &CStr, data: &[u8]| unsafe { each(name.as_ptr(), data.as_ptr(), data.len(), ctx) };
        restbl::sarc_each(unsafe { bytes(p, n) }, call).is_some().into()
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn restbl_pack_raise(
    t: *mut Restbl,
    base: *const Restbl,
    shipped: *const u8,
    shipped_n: usize,
    orig: *const u8,
    orig_n: usize,
    note: Option<Note>,
    ctx: *mut c_void,
) -> c_int {
    guard(-1, || {
        let (t, base) = unsafe { (&mut *t, &*base) };
        let orig = (!orig.is_null()).then(|| unsafe { bytes(orig, orig_n) });
        let call = |key: &[u8], was, now| {
            let Some(note) = note else { return };
            let mut name = [0; 1024];
            unsafe {
                put_string(key, name.as_mut_ptr(), name.len());
                note(name.as_ptr(), was, now, ctx);
            }
        };
        t.pack_raise(base, unsafe { bytes(shipped, shipped_n) }, orig, call).map_or(-1, count)
    })
}
