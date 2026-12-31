//! The C functions of rust/include/lumen_launcher.h. Paths come as the system's own strings (UTF-16 on Windows, bytes
//! elsewhere), NUL-terminated; text goes back through a callback, so no memory changes hands between C++ and Rust.
#![allow(unsafe_code)]

use std::ffi::{OsString, c_char, c_void};
use std::path::PathBuf;

#[cfg(windows)]
pub type PathChar = u16;
#[cfg(not(windows))]
pub type PathChar = u8;

/// Receives a piece of text (UTF-8, not terminated).
pub type Put = unsafe extern "C" fn(ctx: *mut c_void, text: *const c_char, n: usize);

/// Where one text goes: the callback and its context, as the C side passed them.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct Text {
    put: Option<Put>,
    ctx: *mut c_void,
}

impl Text {
    pub fn put(&self, s: &str) {
        if let Some(put) = self.put {
            // SAFETY: the C side keeps callback and context alive for the call it passed them to.
            unsafe { put(self.ctx, s.as_ptr().cast(), s.len()) }
        }
    }
}

/// # Safety
/// p is NUL-terminated.
pub unsafe fn path(p: *const PathChar) -> PathBuf {
    let n = (0..).take_while(|&i| unsafe { *p.add(i) } != 0).count();
    let s = unsafe { std::slice::from_raw_parts(p, n) };
    #[cfg(windows)]
    let s: OsString = std::os::windows::ffi::OsStringExt::from_wide(s);
    #[cfg(not(windows))]
    let s: OsString = std::os::unix::ffi::OsStringExt::from_vec(s.to_vec());
    s.into()
}

/// # Safety
/// p is readable for n bytes, or n is 0.
pub unsafe fn bytes<'a>(p: *const u8, n: usize) -> &'a [u8] {
    if n == 0 { &[] } else { unsafe { std::slice::from_raw_parts(p, n) } }
}

/// Runs f; a panic (a bug here, never the caller's data) becomes `on_panic`, because it must not cross into C++.
pub fn guard<T>(on_panic: T, f: impl FnOnce() -> T) -> T {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).unwrap_or(on_panic)
}
