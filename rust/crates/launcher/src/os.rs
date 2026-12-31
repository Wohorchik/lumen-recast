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
