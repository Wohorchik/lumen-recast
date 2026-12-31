//! runtime/sha256.h over lumen_core::sha256, whose struct has the header's layout.

use std::ffi::c_void;

use lumen_core::sha256::{self, Sha256};

use crate::guard;

/// # Safety
/// data is readable for n bytes, or n is 0.
unsafe fn bytes<'a>(data: *const c_void, n: usize) -> &'a [u8] {
    if n == 0 { &[] } else { unsafe { std::slice::from_raw_parts(data.cast(), n) } }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn sha256_init(s: *mut Sha256) {
    unsafe { s.write(Sha256::new()) }
}

#[unsafe(no_mangle)]
unsafe extern "C" fn sha256_update(s: *mut Sha256, data: *const c_void, n: usize) {
    guard((), || unsafe { (*s).update(bytes(data, n)) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn sha256_final(s: *mut Sha256, out: *mut [u8; 32]) {
    guard((), || unsafe { out.write((*s).clone().finish()) });
}

#[unsafe(no_mangle)]
unsafe extern "C" fn sha256(data: *const c_void, n: usize, out: *mut [u8; 32]) {
    guard((), || unsafe { out.write(sha256::sha256(bytes(data, n))) });
}
