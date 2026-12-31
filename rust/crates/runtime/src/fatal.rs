//! rt_fatal, which writes the words to the log and stops the game.

use std::ffi::{CStr, c_char};

#[cfg(not(test))]
unsafe extern "C" {
    fn rt_fatal(fmt: *const c_char, ...) -> !;
}
#[cfg(test)]
unsafe fn rt_fatal(why: *const c_char) -> ! {
    panic!("rt_fatal: {:?}", unsafe { CStr::from_ptr(why) })
}

/// Stops the game with the fault, which holds no %.
pub(crate) fn fatal(why: &'static CStr) -> ! {
    unsafe { rt_fatal(why.as_ptr()) }
}
