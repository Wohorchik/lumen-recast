//! runtime/trpfd_merge.h over lumen_core::trpfd.

use std::ffi::{CStr, c_char, c_void};
use std::ptr::{null, null_mut};

use lumen_core::trpfd::{self, Error};

use crate::guard;

unsafe extern "C" {
    fn malloc(n: usize) -> *mut c_void;
}

#[unsafe(no_mangle)]
unsafe extern "C" fn trpfd_hash(path: *const c_char) -> u64 {
    trpfd::hash(unsafe { CStr::from_ptr(path) }.to_bytes())
}

#[unsafe(no_mangle)]
unsafe extern "C" fn trpfd_merge(
    input: *const u8,
    n: usize,
    hashes: *const u64,
    nh: usize,
    out: *mut *mut u8,
    removed: *mut usize,
    absent: *mut usize,
) -> *const c_char {
    unsafe {
        out.write(null_mut());
        removed.write(0);
        absent.write(0);
        let input: &[u8] = if n == 0 { &[] } else { std::slice::from_raw_parts(input, n) };
        let hashes: &[u64] = if nh == 0 { &[] } else { std::slice::from_raw_parts(hashes, nh) };
        let merged = match guard(Err(Error::NotATable), || trpfd::merge(input, hashes)) {
            Ok(m) => m,
            Err(Error::NotATable) => return c"not a file table this code reads".as_ptr(),
            Err(Error::NoMemory) => return c"out of memory".as_ptr(),
        };
        if let Some(table) = &merged.table {
            let copy = malloc(table.len()).cast::<u8>(); // the caller releases it with free()
            if copy.is_null() {
                return c"out of memory".as_ptr();
            }
            copy.copy_from_nonoverlapping(table.as_ptr(), table.len());
            out.write(copy);
        }
        removed.write(merged.removed);
        absent.write(merged.absent);
        null()
    }
}
