//! liblumen_launcher.a: what the launcher (launcher-lumen/) reads from files it did not write, in Rust.
//! launcher-lumen/rust/*.cpp answer the launcher's C++ headers with it; include/*.h are the contract.

mod ffi;
mod mods;
mod os;
mod saves;
mod zip;

#[cfg(not(test))] // a test has no cfg_get and rt_log to give it
use lumen_input as _; // the bindings' C functions, for the linker
