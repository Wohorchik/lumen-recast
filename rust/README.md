# Rust parts

Rust versions of the code that reads files the port did not write (save archives, mod archives, mod tables, textures) and
of some pure calculation beside it. The C and C++ files stay and stay the default: a build uses this folder only with
`--rust`.

| Library | Answers the headers | Instead of |
|---|---|---|
| `liblumen_rt.a` (`crates/runtime`), linked into `lumen.exe` | `runtime/restbl.h`, `trpfd_merge.h`, `sha256.h`, `png_write.h`, `tex.h` (the ASTC decoder), `audio_effects.h`, `audio_reverb.h`, `input_map.h`, `input_actions.h` | the nine `.c` files in `RUNTIME_SOURCES` of `tools/build_rust.py` |
| `liblumen_launcher.a` (`crates/launcher`), linked into `LumenRecast.exe` | `launcher-lumen/slots/zip.hpp`, `za_check.hpp`, `save_fs.hpp`, `save_tx.hpp`, `save_importer.hpp`, `mods/mod_zip.hpp`, `mod_install.hpp` through `launcher-lumen/rust/*.cpp`; `runtime/input_map.h` | the seven `.cpp` files in `LAUNCHER_SOURCES` there, and `input_map.c` |

The logic is in `crates/core`: no unsafe code (one call into the SHA instructions aside), no I/O, no global state, no
crates from outside. `crates/runtime`, `crates/input` and `crates/launcher` hold the C boundary and the file work. The C and
C++ headers are the contract, so callers do not know which side answers. A panic does not cross the boundary: it becomes the
function's error; a hash, which has none to give, stops the game with `rt_fatal`; a sound effect or an input gate is skipped.

## Building

`tools/build_rust.py` builds both libraries with the compiler `rust-toolchain.toml` pins (rustup fetches it on first use)
for `x86_64-pc-windows-gnullvm`, the ABI and C runtime of llvm-mingw.

- `tools/build_game.py --rust`: `lumen.exe`, or with `--make-runtime-lib` `liblumen_rt.a` beside `libtotkrt.a`.
  `--runtime-lib` links a `liblumen_rt.a` it finds beside the library, so the player's machine needs no Rust.
- `tools/make_release.py --rust`: a release with both, and the licence texts of the Rust standard library.
- `tools/ci/build_launcher.py`, `tools/ci/build_runtime.py` with `--rust`: the same without a game (CI).

## Checks

`python tools/ci/check_rust.py` (CI, Linux; `--llvm DIR` for Windows programs) runs the format, lint and unit test steps, the
repository's own C and C++ tests with the Rust libraries in place of the old files, and `parity/run.py`.

A parity program links the old C or C++ file, its functions renamed, beside the Rust library and gives both the same
made-up and damaged inputs: results, output bytes, files on disk and refusals must agree. `parity/run.py --effort 1` is the
full run, `--seed N` another one. No program needs game files. That is also the limit of what they show: nobody has
started the game with these libraries.

## Where the two differ on purpose

The parity programs allow these differences or leave such inputs out; any other difference fails them.

- **Mod archives**: names with a NUL or that are not valid Unicode are refused. The staging folder is always beside
  `mods`, also when the path ends in a separator (before the fix of #59 the C++ code put it inside). A path too long for
  Windows is refused before anything is written. A read error of the archive is reported as one, not as a damaged
  archive.
- **Saves**: a read error during a copy or its check is an error (before the fix of #59 the C++ code took it for the end
  of the file, so a cut copy could pass). A folder that cannot be listed or a file whose state cannot be read stops the
  import before the old save is touched, and so does a `manifest.json` beside `save/` that cannot be read (its hashes
  would go unchecked). A junction inside a folder to delete is removed, not followed. The export archive is flushed to
  disk.
- **Resource size table**: sizes whose product does not fit 64 bits are refused instead of wrapping.
- **PNG**: a picture whose size does not fit the format is refused.
- **Reverb, compressor**: a zero reference frequency or a zero ratio gives silence or the plain sound, not NaN. The release
  compiles the C files with fused multiply-add, the Rust code rounds each step, so samples differ in the last bits (at most
  about -118 dB RMS in the parity runs); against the C files built without fusing they are identical.
- **Input**: an action or button number out of range is ignored instead of read past the table.

## What stays in C, C++ and Python, and why

- `recomp/`, the generated C, `cpu.h`, `simd*.h`: tied to each other and checked against Unicorn and the game's own code.
- `kernel.c`, `memory.c`, `loader.c`, the NVN and Vulkan layers, `tex_deswizzle`: they work on raw guest memory and the GPU.
  Rust would be `unsafe` from end to end there, and without the game nothing here could show that it behaves the same.
- `audio_mixer.c`, the SDL and Win32 code: calls into the system rather than logic.
- The launcher's windows, `ini.cpp`, `slots.cpp`: they read the port's own files; little to gain.
- The Python tools and the updater: already memory safe.
- `tools/hactool`, `tools/ncz.py` and what else unpacks game content: not touched.
