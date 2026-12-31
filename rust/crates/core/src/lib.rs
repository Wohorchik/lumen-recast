//! What Lumen Recast reads from files it did not write: save archives and saves, mod archives, the tables mods change,
//! game textures, the sound effects' parameters, key bindings. No unsafe code here except the call into the SHA
//! instructions (sha256.rs), no I/O and no global
//! state, so every module can be tested and fuzzed on any machine.

pub mod astc;
pub mod audio;
pub mod bytes;
pub mod crc32;
pub mod inflate;
pub mod input;
pub mod modzip;
pub mod png;
pub mod restbl;
pub mod savezip;
pub mod sha256;
pub mod trpfd;
pub mod zasave;
