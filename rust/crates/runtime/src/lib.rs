//! liblumen_rt.a: the functions of runtime/trpfd_merge.h, restbl.h, sha256.h, png_write.h,
//! tex.h (ASTC), audio_effects.h, audio_reverb.h, input_map.h and input_actions.h, answered by
//! lumen-core. The C headers stay the contract; a build picks either the .c files or this library
//! (tools/build_game.py --rust).

#[allow(unsafe_code)]
mod astc_ffi;
#[allow(unsafe_code)]
mod audio_ffi;
#[allow(unsafe_code)]
mod fatal;
#[allow(unsafe_code)]
mod hash_ffi;
#[allow(unsafe_code)]
mod png_ffi;
#[allow(unsafe_code)]
mod restbl_ffi;
#[allow(unsafe_code)]
mod trpfd_ffi;

#[cfg(not(test))] // a test has no cfg_get and rt_log to give it
use lumen_input as _; // the bindings' C functions, for the linker

/// Runs f; a panic (a bug here, never the caller's data) becomes `on_panic`, because it must not cross into C.
pub(crate) fn guard<T>(on_panic: T, f: impl FnOnce() -> T) -> T {
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).unwrap_or(on_panic)
}
