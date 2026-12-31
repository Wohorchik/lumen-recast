//! The functions and the variable of runtime/input_map.h and input_actions.h (and the two gates of input.h), answered
//! by lumen_core::input. A crate of its own because both static libraries hold it: the game reads its bindings through
//! it, and the launcher's Controls page writes what the game's menu would. Like input_map.c it takes the settings and
//! the log from whoever links it: cfg_get, cfg_double and rt_log are runtime/cfg.c and the log in the game, and
//! launcher-lumen/input_bindings.cpp's in the launcher.

#[allow(unsafe_code)]
mod ffi;

/// Runs f; a panic (a bug here, never the caller's data) becomes `on_panic`, because it must not cross into C.
pub(crate) fn guard<T>(on_panic: T, f: impl FnOnce() -> T) -> T {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).unwrap_or(on_panic)
}
