//! liblumen_launcher.a: what the launcher (launcher-lumen/) reads from files it did not write, in Rust.
//! launcher-lumen/rust/bridge.cpp answers the launcher's C++ headers with it; include/lumen_launcher.h is the contract.

mod ffi;
mod os;
mod zip;
