//! The few Windows calls std has no word for, with what stands in for them where the tests run on Linux.
#![allow(unsafe_code)]

/// A path as the file system compares it: upper case by Windows' own table.
#[cfg(windows)]
pub fn folded(path: &str) -> Vec<u16> {
    #[link(name = "user32")]
    unsafe extern "system" {
        fn CharUpperBuffW(text: *mut u16, len: u32) -> u32;
    }
    let mut w: Vec<u16> = path.encode_utf16().collect();
    // SAFETY: the buffer is ours and len is its length; no terminator is needed.
    unsafe { CharUpperBuffW(w.as_mut_ptr(), w.len() as u32) };
    w
}

#[cfg(not(windows))]
pub fn folded(path: &str) -> Vec<u16> {
    path.to_uppercase().encode_utf16().collect()
}

/// Text of the console's code page (866 on a Russian Windows), which old packers write names in.
#[cfg(windows)]
pub fn console_text(raw: &[u8]) -> String {
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn MultiByteToWideChar(page: u32, flags: u32, from: *const u8, n: i32, to: *mut u16, room: i32) -> i32;
    }
    const CP_OEMCP: u32 = 1;
    let Ok(n) = i32::try_from(raw.len()) else { return String::new() };
    let mut wide = vec![0u16; raw.len()]; // never more units than bytes
    // SAFETY: both buffers are as long as said.
    let got =
        if n > 0 { unsafe { MultiByteToWideChar(CP_OEMCP, 0, raw.as_ptr(), n, wide.as_mut_ptr(), n) } } else { 0 };
    String::from_utf16_lossy(&wide[..got.max(0) as usize])
}

#[cfg(not(windows))]
pub fn console_text(raw: &[u8]) -> String {
    raw.iter().map(|&b| b as char).collect()
}

/// Bytes this user can still write to the disk that holds `folder`; None when the system does not say.
#[cfg(windows)]
pub fn free_space(folder: &std::path::Path) -> Option<u64> {
    use std::os::windows::ffi::OsStrExt;
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetDiskFreeSpaceExW(folder: *const u16, ours: *mut u64, total: *mut u64, free: *mut u64) -> i32;
    }
    // a network share is only taken with a separator at its end
    let name: Vec<u16> = folder.join("").as_os_str().encode_wide().chain([0]).collect();
    let mut ours = 0;
    // SAFETY: the name is NUL-terminated, and the numbers that are not wanted may be NULL.
    let ok = unsafe { GetDiskFreeSpaceExW(name.as_ptr(), &mut ours, std::ptr::null_mut(), std::ptr::null_mut()) };
    (ok != 0).then_some(ours)
}

#[cfg(all(target_os = "linux", target_pointer_width = "64"))]
pub fn free_space(folder: &std::path::Path) -> Option<u64> {
    use std::os::unix::ffi::OsStrExt;
    /// struct statvfs of 64-bit glibc and musl: 112 bytes, of which only the first fields are read.
    #[repr(C)]
    struct Statvfs {
        block: u64,
        fragment: u64,
        blocks: u64,
        free: u64,
        ours: u64,
        rest: [u64; 11],
    }
    unsafe extern "C" {
        fn statvfs(path: *const std::ffi::c_char, out: *mut Statvfs) -> i32;
    }
    let name = std::ffi::CString::new(folder.as_os_str().as_bytes()).ok()?;
    let mut s = Statvfs { block: 0, fragment: 0, blocks: 0, free: 0, ours: 0, rest: [0; 11] };
    // SAFETY: the name is NUL-terminated and the structure is no smaller than the system's.
    (unsafe { statvfs(name.as_ptr(), &mut s) } == 0).then(|| s.ours.saturating_mul(s.fragment))
}

/// Only the tests run on other systems: there an install finds out while it writes.
#[cfg(not(any(windows, all(target_os = "linux", target_pointer_width = "64"))))]
pub fn free_space(_: &std::path::Path) -> Option<u64> {
    None
}

/// Whether the game can open the path. It and C++'s file functions stop at 259 characters of a file's path and 247 of a
/// folder's, std does not: a file beyond that would be written and never be read.
#[cfg(windows)]
pub fn reachable(p: &std::path::Path, folder: bool) -> bool {
    use std::os::windows::ffi::OsStrExt;
    let units = |p: &std::path::Path| p.as_os_str().encode_wide().count();
    let whole = std::path::absolute(p).unwrap_or_else(|_| p.to_path_buf());
    let above = if folder { &whole } else { whole.parent().unwrap_or(&whole) };
    units(&whole) <= 259 && units(above) <= 247
}

#[cfg(not(windows))]
pub fn reachable(_: &std::path::Path, _: bool) -> bool {
    true
}

/// Renames a file or folder in one step and has it on disk before it returns. A file at `to` is replaced; a folder is
/// not on Windows, and only an empty one elsewhere. Never a copy to another drive: that would not be one step. Unlike
/// std's calls it knows no path over MAX_PATH; the C++ code and the game do not either.
#[cfg(windows)]
pub fn replace(from: &std::path::Path, to: &std::path::Path) -> std::io::Result<()> {
    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn MoveFileExW(from: *const u16, to: *const u16, flags: u32) -> i32;
    }
    const REPLACE_EXISTING: u32 = 1;
    const WRITE_THROUGH: u32 = 8;
    use std::os::windows::ffi::OsStrExt;
    let wide = |p: &std::path::Path| p.as_os_str().encode_wide().chain([0]).collect::<Vec<u16>>();
    let (from, to) = (wide(from), wide(to));
    // SAFETY: both strings are NUL-terminated and outlive the call.
    let done = unsafe { MoveFileExW(from.as_ptr(), to.as_ptr(), REPLACE_EXISTING | WRITE_THROUGH) };
    if done != 0 { Ok(()) } else { Err(std::io::Error::last_os_error()) }
}

#[cfg(not(windows))]
pub fn replace(from: &std::path::Path, to: &std::path::Path) -> std::io::Result<()> {
    std::fs::rename(from, to)
}
