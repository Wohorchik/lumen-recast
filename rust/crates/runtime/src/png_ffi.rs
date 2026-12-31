//! runtime/png_write.h over lumen_core::png.

use std::ffi::{CStr, c_char, c_int};
use std::fs::File;
use std::io::Write;

use lumen_core::png;

use crate::guard;

/// The file a narrow path of the runtime names: bytes as they are on Linux.
#[cfg(unix)]
fn create(path: &CStr) -> Option<File> {
    use std::os::unix::ffi::OsStrExt;
    File::create(std::ffi::OsStr::from_bytes(path.to_bytes())).ok()
}

/// The file a narrow path of the runtime names: UTF-8, which platform/win32.c builds it in and lumen.manifest makes the
/// code page of fopen.
#[cfg(windows)]
fn create(path: &CStr) -> Option<File> {
    File::create(path.to_str().ok()?).ok()
}

/// False when the system reports only now that the bytes did not reach the disk (quotas, network drives); File's own
/// drop says nothing.
#[cfg(unix)]
fn close(f: File) -> bool {
    unsafe extern "C" {
        fn close(fd: c_int) -> c_int;
    }
    unsafe { close(std::os::fd::IntoRawFd::into_raw_fd(f)) == 0 }
}

#[cfg(windows)]
fn close(f: File) -> bool {
    drop(f);
    true
}

#[unsafe(no_mangle)]
unsafe extern "C" fn png_write_rgb(path: *const c_char, rgba: *const u8, w: u32, h: u32) -> c_int {
    guard(0, || {
        let Some(n) = (w as usize * 4).checked_mul(h as usize).filter(|&n| n <= isize::MAX as usize) else { return 0 };
        let rgba = if n == 0 { &[] } else { unsafe { std::slice::from_raw_parts(rgba, n) } };
        let Some(file) = png::encode_rgb(rgba, w, h) else { return 0 };
        let Some(mut f) = create(unsafe { CStr::from_ptr(path) }) else { return 0 };
        let written = f.write_all(&file).is_ok();
        (close(f) && written).into()
    })
}
