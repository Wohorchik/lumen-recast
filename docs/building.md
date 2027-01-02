# Building from source

For Windows releases, `tools/make_release.py` needs 7-Zip (set `SEVEN_ZIP` to the executable if needed) and Windows expand.exe to extract Tcl/Tk on a cold build. It sets `UV_CACHE_DIR` to `<MAIN_ROOT>/toolchain/uv-cache` for the bundled Python packages. For a one-off retry with a suspect cache, set `UV_NO_CACHE=1` only in the build process environment. Use a fresh disposable output directory. The script removes an existing output tree.

How to build Lumen Recast, the PC port of Pokémon Legends: Z-A 2.0.2 (game profile `games/za/game.toml`, version name `v202`), from source. The repository grew out of the base project's port of another game, and some tools below still carry that game's versions; each step says which it is.

Windows 10 or later, an x86-64 CPU with SSE4.2, and a GPU with Vulkan 1.3; `VK_EXT_external_memory_host` is recommended
(without it CPU-visible pools get shadow storage, slower and larger, see `vk_no_host_import` in [settings.md](settings.md)). The
default build targets x86-64-v3 (AVX2/FMA); a CPU without them builds with `--cpu v2` instead and runs slower (see
"Build"). Allow tens of GB for the work folder: the base project's first game needed about 60 GB, with about 55 GB free while its extraction ran and about 35 GB kept afterwards; Z-A's figures have not been measured here.

Players who only want to play can use the [installer](installer.md) instead: it builds the game on their machine
without this toolchain.

## Toolchain

Versions are the ones the build was verified with; newer patch releases are fine.

| Tool | Version | Install | Used for |
|---|---|---|---|
| MSYS2 UCRT64 | clang/lld 23.1.3 | msys2.org installer to `C:\msys64`, packages below | compiling the generated C and the runtime |
| Visual Studio Build Tools | 2026, C++ workload, Windows SDK 10.0.26100 | winget `Microsoft.VisualStudio.BuildTools` with `--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended` | the linker .NET NativeAOT calls |
| .NET SDK | 10.0 | winget `Microsoft.DotNet.SDK.10` | the shader translator (`totk_xlate.exe`) |
| Vulkan SDK | 1.4.363 | winget `KhronosGroup.VulkanSDK` | validation layers, `vulkaninfo` |
| uv | 0.13 | standalone installer from astral.sh | the two Python environments and the Windows release bundle |
| hactool | 1.4.0 @ `1d64a83` | `.venv\Scripts\python tools\build_hactool.py`, see below | NCA and update extraction |

MSYS2 packages, after `pacman -Syuu` (run it twice; the first pass updates the core and exits):

```sh
pacman -S --needed --noconfirm mingw-w64-ucrt-x86_64-{clang,lld,ninja,gcc,make,pkgconf,sdl3,opus,libvpx,zstd,vulkan-devel,\
vulkan-memory-allocator,vulkan-validation-layers,shaderc,spirv-tools} base-devel git unzip
```

`ffmpeg` from MSYS2 is a GPLv3 build and is never linked; the movies go through libvpx.

PATH:

- Add `C:\Program Files (x86)\Microsoft Visual Studio\Installer` to the user PATH: NativeAOT needs `vswhere.exe`, or
  the publish fails at the link step (MSB3073).
- Another `cmake` or `ninja` earlier on PATH (a 32-bit winlibs MinGW, for example) is picked up by accident. The build
  scripts call Ninja from `C:\msys64\ucrt64\bin` themselves; from a shell, put `C:\msys64\ucrt64\bin` first.

### hactool

`tools/build_hactool.py` fetches SciresM/hactool at `1d64a83` into `toolchain\src\hactool`, applies the three patches in
`tools/hactool/` and builds a static `toolchain\hactool\hactool.exe` with MSYS2 UCRT64 gcc (a few seconds):

- `portable.patch`: the parts of MacNativeGames' `build_hactool()` that run on Windows, the `MNG_TITLE_KEYS` variable and
  the two BKTR fixes in `nca.c` for the subsection table padding and the subsection layout of newer cumulative updates;
- `unicode.patch`: a manifest with `<activeCodePage>UTF-8</activeCodePage>`, so paths under a non-ASCII user profile
  reach it intact;
- `mbedtls-asm-clobbers.patch`: the `memory` and `cc` clobbers the bundled mbedtls 2.6.1's x86-64 multiply asm lacks.
  Without them a clang build (a Linux build) fails every RSA signature check and the update merge stops.

hactool reads `-k <prod.keys>`; MSYS2 shells set `HOME`, which hides its default key location, so pass `-k` there.

## Build

From the repository root, in PowerShell. The version name for Z-A is `v202`. The tools default to `v121` (the base project's first game) when `--version` is left out, so always pass `--version v202` with `build_game.py`.

The route the code supports for Z-A is `installer/prepare_za.py`, which `LumenRecast.exe --prepare` runs (`launcher-lumen/launcher.cpp`, `run_prepare`) and which is documented in its own docstring. It expects a release folder (see "Release layout" in [installer.md](installer.md)): the bundled `python\`, `llvm\`, `bin\` (`hactool.exe`, `ninja.exe`, `totk_xlate.exe`) and `runtime\` with a prebuilt `libtotkrt.a`; `--root`, `--toolchain`, `--ninja`, `--deps` and `--runtime-lib` point elsewhere. In order, it does what steps 2, 4 and the copying part of 5 below do by hand (it copies the prebuilt translator instead of building it, and only copies the shader files; the warm-up runs at the first start):

1. Python environments (once). `.venv` runs the lifter and the build; `.venv-py314` runs the extraction scripts, which
   need the stdlib `compression.zstd` of Python 3.14:

   ```powershell
   uv venv --python 3.12 .venv
   uv pip install --python .venv/Scripts/python.exe -r tools/requirements.txt
   uv venv --python 3.14 .venv-py314
   uv pip install --python .venv-py314/Scripts/python.exe -r tools/requirements-py314.txt
   ```

2. Extract and check. The Z-A tools take their paths as arguments, not from `config.local.toml`. `tools/za_recon.py` unpacks an NSZ or XCZ and extracts the Program ExeFS of the update (`rtld`, `main`, `sdk` and `main.npdm`); `installer/za_check.py` accepts it only when `main` carries the build id `B1F12FD919EAE86A` and `main.npdm` names the title `0100F43008C44000`; `tools/extract_game_romfs.py --game za` merges the update onto the base RomFS with hactool and writes `romfs.bin` and `index.json`:

   ```powershell
   .venv-py314\Scripts\python tools\za_recon.py --base <base> --update <update> --keys <prod.keys> --work <dir> --out <report.json>
   .venv-py314\Scripts\python tools\extract_game_romfs.py --game za --base <base.nsp> --update <update.nsp> --keys <prod.keys> --hactool toolchain\hactool\hactool.exe --out <romfs dir>
   ```

   `tools/extract.py`, which the base project's first game used, checks its game against a table of known hashes and is not what Z-A uses; `config.example.toml` and `config.local.toml` belong to it.

3. Shader translator (no game files; again after a change to its sources, and `tools\make_release.py` stops on an older
   one). This publishes `build\xlate\totk_xlate.exe`:

   ```powershell
   .venv\Scripts\python tools\build_xlate.py
   ```

4. Lift the modules to C with the Z-A patch table, then compile and link `lumen.exe`. `--expected` names a file of module hashes that `za_check.write_local_expected` writes from your own ExeFS (`expected-local.json`; nothing with hashes is shipped). Nothing but `prepare_za.py` writes it: `python installer/prepare_za.py --check-only --exefs <exefs dir> --out <dir>` does the version check and writes `<dir>/expected-local.json`. `za_recon.py` leaves the ExeFS under `<work>/update/exefs` and unpacked NSPs as `<work>/<base|update>.unpacked.nsp`:

   ```powershell
   .venv\Scripts\python recomp\gen.py --exefs <exefs dir> --out generated\v202 --patches recomp\patches-v202.txt
   .venv\Scripts\python tools\build_game.py --game za --version v202 --gen generated\v202 --out build\v202 --expected <expected-local.json> --exefs <exefs dir> --romfs <romfs dir>
   ```

   For Z-A, `build_game.py` stops when the generated C has no `fps60` patch set (`gen.py` run without `--patches`), because that game runs at 30 fps. `--no-fps60` builds it anyway.

   `recomp/patches-v202.txt` holds one patch set so far, `fps60` (frame mode 0, present every vsync). The base project's other sets (resolution, zstd, the frame step) are not defined for Z-A.

   `--cpu v2` targets x86-64-v2 (SSE4.2, no AVX2/FMA) for older CPUs; the default `v3` needs AVX2. The v2 build links
   `runtime/fma.c`, a correctly rounded software fma the FP lowering needs, and runs slower. Inline assembly,
   target attributes and intrinsics are not bound by `-march`, so a v2 build runs `tools/check_isa.py` over the runtime
   objects before it links: any AVX, BMI or other instruction above x86-64-v2 outside a function listed there as
   dispatched by a runtime CPU check stops the build.

   `gen.py` sizes its emit pool from the CPU count and the free memory; `--jobs N` sets it, and so does the environment variable `TOTK_LIFT_JOBS=N`. When a worker runs out of memory, the pool restarts with half the workers (`emit: out of memory with N workers, retrying with M`), down to one; only an out-of-memory error with one worker fails the step.

   Build times (about 15 s to lift, about 200 s for a clean compile on 24 threads) were measured on the base project's first game; Z-A's have not been measured here. Later builds recompile only what changed.
   A compiler cache in front of clang shortens it further: with `SCCACHE` set to an sccache executable, `build_game.py`
   writes it into the ninja file ahead of `cc`, and every lift rewrites the generated chunks with the same contents, so
   a second build of the same version hits all of their objects:

   ```powershell
   $env:SCCACHE = "path\to\sccache.exe"
   .venv\Scripts\python tools\build_game.py --game za --version v202 --expected <expected-local.json>
   ```
   `--patches` builds in the frame-rate and other patch sets, switchable at run time. The link copies
   `SDL3.dll`, `libiconv-2.dll` and `libopus-0.dll` next to the exe.

5. Prepare the shaders. For Z-A this is `shader-prep/prepare_shaders.py`, which `prepare_za.py` copies next to `lumen.exe` together with `data/za-shader-list.bin` (shader code hashes and bind state, no shader code). It reads `arc/data.trpfs` from your own `romfs/romfs.bin` with the Oodle decompressor ooz (GPLv3, not shipped: `prepare_za.py` fetches it on your PC with `--ooz-consent`), writes `seed-programs.bin` and `seed-answers.bin`, and runs `lumen.exe --prepare-shaders`. `runtime/boot.c` starts it by itself at the first start (with a progress window) when `shader-prepared.bin` is missing; `TOTK_PREP_SPLASH=0` turns that off. Without it the game translates each shader and builds each pipeline on first use and stutters until the caches fill. The AMD driver keeps its pipeline cache per exe path and holds a limited amount: preparing another build folder can
   evict this one's. `lumen.exe --warm-shaders` rebuilds it from the shader cache.
   `tools/prepare_shaders.py` is the base project's first game's version of this step, driven by that game's shader list (`refs\MacNativeGames`, `tools\fetch_refs.sh`), and is not used for Z-A.

6. Run. The game keeps running when its window loses the focus (`assume_focus = 1` in `lumen.ini`, the default; the
   Game tab switches it). With 0 it pauses, as it does on the Switch when Home is pressed.

   ```powershell
   build\v202\lumen.exe
   ```

Settings live in `lumen.ini` next to `lumen.exe` ([lumen.ini.example](../lumen.ini.example) lists them). Saves go to the `profile` folder that `build_game.py` sets (`--profile` changes it; the base project's first game used `build\profile` for `v121` and `build\profile-<ver>` for the others; the Z-A default has not been checked).

Not adapted to Z-A, from the base project's first game: `tools/make_romfs_patches.py` (the RomFS overlay with the frame-rate fix and the Xbox and PC button prompts of that game's files; Z-A's PC and PlayStation prompts come from `tools/make_za_icons.py`, see [controls.md](controls.md)), `tools/extract.py`, `tools/prepare_shaders.py` and `tools/shader_census.py`.

### Rust parts (optional)

`tools/build_game.py --rust` and `tools/make_release.py --rust` answer part of the runtime and of the launcher from `rust/`
instead of the C and C++ files: the ZIP readers, the save import, the mod installer, the mod tables, the texture decoder and
some more ([rust/README.md](../rust/README.md)). Rust comes from rustup, which fetches the version `rust/rust-toolchain.toml`
pins. For `build_game.py` pass `--toolchain` with an llvm-mingw folder; linking with MSYS2's libraries has not been tried.
Nothing needs Rust without the switch.

### Portable folder

`.venv\Scripts\python tools\package_build.py --version <ver>` (not tried for Z-A) writes `build\<ver>-portable`, which runs on another of
your machines without MSYS2, Python or .NET. `romfs.bin` stays out unless you pass `--with-romfs`; otherwise put it in
`romfs\` next to the exe or point `TOTK_ROMFS` at its folder. Run `lumen.exe --prepare-shaders` once in the copied
folder. The folder holds code and data derived from your game: for your own machines only.

### Profile-guided build

`build_game.py --pgo <file>.profdata` compiles the generated code at -O2 with an execution profile, and the runtime
with it too: hot paths laid out straight, hot calls inlined, code that never ran compiled for size. On the base project's first game (1.4.3) the fight
bench ran 12-15% faster per frame and a fight outside the training about 6%. On Z-A, a walking route without a frame
limit ran about 5% faster than -O2 and 6% faster than -O1 (fights not measured). The Z-A installer
(`installer/prepare_za.py`) does not use a profile: players get the -O1 build.

A profile only fits the generated C it was trained on: functions are matched by name and control-flow hash, so a
function whose C changes loses its counts without a warning. Retrain after a lifter or generator change, from a clean
`recomp/`. The instrumented build needs llvm-mingw, as MSYS2's clang has no profile runtime:

```powershell
$llvm = "toolchain\llvm-mingw-<date>\llvm-mingw-<date>-ucrt-x86_64"
.venv\Scripts\python tools\build_game.py --game za --version <ver> --expected <expected-local.json> --out build\<ver>-pgogen --toolchain $llvm --pgo gen
```

Play `build\<ver>-pgogen\lumen.exe` through varied scenes (fights, towns, menus) for 20-30
minutes; it is slower than a normal build. It writes `build\<ver>-pgogen\pgo\*.profraw` every minute and at exit.
Scripted runs from saves (`tools/run_game.py`) add to the same file. Then:

```powershell
.venv\Scripts\python tools\pgo.py merge build\<ver>-pgogen --version <ver>
```

writes `build\pgo\pgo-<ver>.profdata` and its record (`.json`: the `recomp/` tree it fits). `make_release.py` ships every
profile of `build\pgo` in `data\` and warns when a record names another `recomp/` tree than the one released.

## Linux (native build, unverified)

Lumen Recast is played on Windows; on Linux the supported way is Proton (not yet written up). The runtime keeps the
base project's Linux half: SDL3 for the window, input and menu (`*_sdl.*` in place of `*_win.*`) and
`runtime/platform/linux.c` for `platform.h`. Status: every `runtime/` file compiles for x86-64 Linux with clang 20 and
the runtime links except for the symbols the generated `modules.c` supplies. The game itself has not been built or run
natively.

- clang 19 or later and lld: `runtime/ui/menu.cpp` embeds its font with `#embed`, which clang 18 does not take in C++,
  and clang 18 also refuses `__builtin_cpu_supports("sha")` in `runtime/sha256.c`.
- The libraries `build_game.py` links on Linux: Vulkan (loader and headers), SDL3, Opus, libvpx, zstd; the Vulkan
  Memory Allocator header is fetched into `toolchain/vma/` when the system has none. On Arch, for example:

  ```sh
  pacman -S --needed clang lld ninja sdl3 opus libvpx zstd vulkan-headers vulkan-icd-loader
  ```

- A Vulkan 1.3 driver. Linux uses shadow storage by default (`TOTK_SHADOW`), so the GPU's `VK_EXT_external_memory_host`
  goes unused.
- Linux 6.7 or later for the write watch (userfaultfd write protection with `PAGEMAP_SCAN`).
- The first-start shader preparation runs `python3` from PATH (or `LUMEN_PYTHON`) and waits without a progress window,
  which is Windows only. The setup (`installer/prepare_za.py`) and `tools/prepare_shaders.py` still name Windows files
  (`SDL3.dll`, `hactool.exe`, `lumen.exe`, `ooz.dll`), so a Linux install from scratch does not work yet.

## Checks

Before a commit:

- `python tools/check_content.py --staged`: nothing game-derived is staged. CI runs the same check;
  `git config core.hooksPath .githooks` runs it before each local commit.
- `build\<ver>\lumen.exe --selftest`: layout, dispatch table and host-function registry, without game files.

A change to the settings passes `lumen.exe --probe-cfg` (a probes build, below) and `python tests\settings_doc_check.py`, which fails
when a setting is described neither in `lumen.ini.example` nor in [settings.md](settings.md). A change to the mods' ExeFS patches
(`tools/exefs_patches.py`, `runtime/mods.c`, the `folded.txt` of `recomp/gen.py`) passes
`.venv\Scripts\python tests\exefs_patches_test.py`, which makes its own modules and runs `gen.py` on one with a jump
table (no game files), and `lumen.exe --probe-mods` (a probes build).

A first look at a Pokemon Legends: Z-A dump (`tools/za_recon.py`, run under `.venv-py314` with `--base`, `--update`, `--keys`,
`--work` and `--out`, or `--exefs <dir>` on an extracted ExeFS) writes a metadata-only report of the NSOs, main.npdm,
SDK version strings and the imports the runtime does not override; `python tests\za_recon_test.py` checks it on made-up
files (no game files, no keys).

The lifter (`recomp/`) and the CPU headers (`runtime/cpu.h`, `runtime/simd.h`) are checked against Unicorn. Every lifter
change passes these, all run with `.venv`:

| Test | Checks | Game files |
|---|---|---|
| `tests\diff\lift.py` | instructions sampled from the extracted modules; `--coverage` lists every word the lifter rejects or traps | yes |
| `tests\diff\simd.py` | the whole FP/SIMD encoding space | no |
| `tests\diff\atomic.py` | exclusive load/store sequences and ARMv8.1 atomics | no |
| `tests\diff\func.py` | whole functions as the generator emits them, loops, jump tables and calls included (calls go to a stub that checks the registers at the call) | yes |
| `tests\flags_check.py` | the function-local flag helpers of `runtime\cpu.h` against its packed ones | no |
| `tests\excl_mt.py` | the exclusive monitor helpers under contention and ABA, on several threads | no |
| `tests\jumptables_check.py` | `recomp/jumptables.py` against a Unicorn oracle; must report 0 disagreements, on every version built | yes |

The GPU-portability checks need no game files and no GPU (the CI runs them):

| Test | Checks |
|---|---|
| `tests\sg_plan_check.py` | the subgroup plan of `runtime\vk_sg_plan.h` (pinned stages, lanes the translator is told per stage) for NVIDIA-, RDNA-, GCN- and Intel-shaped devices, and a lane model of the translator's 32-lane warp emulation on 64 and 128 lanes |
| `tests\spirv_scan_test.py` | `tests\spirv_scan.py` on made-up modules |
| `tests\spirv_scan.py --headers --val` | the runtime's own shaders (`runtime\*_spv.h`): spirv-val for Vulkan 1.3, no NVIDIA-only capabilities |

`python tests\spirv_scan.py <shader cache dir>` runs the same scan over translated game shaders; it only reads them.

The rows that need game files read the extracted modules of one version; how the tests find a Z-A ExeFS (they were written for `build/extracted/<ver>` of the base project's first game) has not been checked.

A `--cpu v2` build passes the same differential tests with `--cflags=-march=x86-64-v2`; they compile `runtime/fma.c`
too, so they check the software fma the v2 build links rather than the C runtime's.

Runtime probes are developer checks that the player's `lumen.exe` does not carry. `tools/build_game.py --probes`
adds them (`tests/probes/` and the `LUMEN_PROBES` parts of the runtime), each as a mode of that `lumen.exe`:
`--probe-cfg`, `--probe-mods`, `--probe-playtime`, `--probe-discord`, `--probe-save`, `--probe-kernel`,
`--probe-gfx-abi`, `--probe-nvn`, `--probe-nvn-tex`, `--probe-astc` (needs a GPU), `--probe-dpi` and `--probe-window`
(opens a window). `--probe-kernel` starts the game's modules and needs its files, and so does
`--probe-libc`: it loads the ExeFS and compares the host versions of memcpy, memset, memmove, memcmp, strlen, strcmp
and strncmp (`runtime/ov_libc.c`, setting `host_libc`) with the sdk's lifted ones on random inputs, then times both;
it ends with `probe-libc: passed` when every result, register and byte matches.

CI builds the runtime without a game: `python tools\ci\build_runtime.py` (Python 3.14, Windows) downloads the pinned
compiler and headers, compiles all of `runtime\` with the release's flags against a made-up two-module layout, links a
`lumen.exe` that holds no game code and runs `--selftest` and the probes that need neither the game nor a GPU. It shows
compile and link errors before a merge; it does not show that the game runs.

`python tools/ci/check_rust.py` compares the Rust parts with the C and C++ files they stand in for ([rust/README.md](../rust/README.md)).

Shaders: `.venv-py314\Scripts\python tools\shader_census.py --version <ver> --translate` extracts every Maxwell shader
to `build\<ver>\shaders\` and runs it through the translator and `spirv-val`; failure groups go to `failures.txt`.
`tools\xlate_smoke.py` checks the translator alone, without game files.

## Reverse engineering (optional)

- Ghidra 12.1.2 with Adubbz's Ghidra-Switch-Loader in `toolchain\ghidra\` (JDK 21) opens the game modules (NSO).
- `tools\fetch_refs.sh` clones the upstream projects this port builds on into `refs\`, read-only.
