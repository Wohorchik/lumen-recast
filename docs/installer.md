# Installer

A public release that turns the player's own game files into a playable Pokémon Legends: Z-A folder (version 2.0.2). The release carries no game data and no code derived from the game: the setup builds the game on the player's machine. The installed folder holds only the game; the setup and its tools stay outside it.

The repository holds two setups, and only the first was written for Z-A:

- **`installer/prepare_za.py`**, which `LumenRecast.exe --prepare` runs. This is Z-A's setup, written for version 2.0.2. It has no window of its own; the Lumen Recast launcher starts it and reports its exit code. Sections "What the player does" to "Setup steps" describe it, from reading its code (it has not been run for this documentation).
- **The setup window and its step pipeline** (`installer/gui.py`, `steps.py`, `cli.py`, started by `LumenRecast-Setup.exe`), inherited from the base project, which built another game. Its checks list only that game's updates (`installer/layout.py`, `SUPPORTED`: 1.2.1, 1.4.3, 1.1.0), and `steps.py` has no Z-A code, so it would not accept Z-A files as they are. It is kept in the repository and the release builder still packs and starts it. Whether it works for Z-A is not verified; "The inherited setup window" and the sections after it describe it as the base project built it, and say where a fact belongs to that game.

## What the player does

1. Downloads the release archive from GitHub Releases (none is published yet) and unpacks it anywhere. The release folder holds `LumenRecast.exe` (the launcher, `launcher-lumen/`). The inherited setup window (`LumenRecast-Setup.exe`) is not part of the Z-A release.
2. Gives the setup:
   - the base game (NSP or NSZ, title `0100F43008C44000`) and the 2.0.2 update (NSP or NSZ, title `0100F43008C44800`); an NSZ is unpacked by the setup itself;
   - their `prod.keys` (read by the tools, never printed);
   - optionally an output folder (`--out`; the default is `build\lumen-prepare` of the release folder, where the launcher looks for the game).
3. `LumenRecast.exe --prepare --base <game> --update <update> --keys <prod.keys> [--out DIR]` runs the bundled `python\python.exe installer\prepare_za.py --root <release folder>` with the same arguments, without a console window. The launcher asks, in a dialog (skipped once `buildumen-prepareoozooz.pyd` exists; with another `--out` it asks every run), whether the Oodle decompressor ooz (GPLv3, not shipped) may be downloaded from PyPI for the shader warm-up (`pyooz 0.0.8`, hash-checked); a yes adds `--ooz-consent`.
4. Waits for the setup, one time. It exits with a code the launcher passes on: 0 ready, 1 the ExeFS is missing or unreadable (also a file missing from `bin`, or the bundled Python not starting), 2 the game is not 2.0.2 (the message names the file, the expected build id and the one found), 3 lifting or `build_game.py` failed, 4 extracting the ExeFS or RomFS failed.
5. Plays `lumen.exe` from the output folder. The source NSP, NSZ or XCI can be deleted.

The game folder after a successful run (`prepare_za.py` writes `.lumen-ready` last, only after the build succeeded, so an old `lumen.exe` left in the folder never counts as ready):

```
<game folder>/
  lumen.exe, SDL3.dll, libopus-0.dll, totk_xlate.exe, totk_xlate.id, and the runtime's other files from build_game.py
  romfs-index.bin
  exefs/                         the 2.0.2 ExeFS: main, main.npdm, rtld, sdk
  romfs/                         romfs.bin and index.json: the base game with the update merged
  expected-local.json            SHA-256 of the modules of your own ExeFS (made on your machine, never shipped)
  tools/prepare_shaders.py, data/za-shader-list.bin   the first-start shader warm-up
  ooz/ooz.pyd                    only when you agreed to the download
  .lumen-ready
```

`lumen.ini`, `profile/` (saves), `mods/`, `logs/` (`totk.log` of the last run, `totk.1.log` to `totk.4.log` before it; the log keeps the base project's name) and the shader caches are created when the game runs.

## Updating the port

Running `prepare_za.py` again on the same folder reuses `exefs/` when `exefs/main` is there and `romfs/` when `romfs/index.json` is there, skips the lift when a lifted folder is given (`--gen`) or `prepare-work\gen\layout.json` is already there, rebuilds `lumen.exe`, and writes `.lumen-ready` after the build. It does not read `totk-install.json` or `%LOCALAPPDATA%\TotK Recomp\setup.json`; those belong to the inherited window below. Whether saves and settings survive a rebuild was not tested here: `prepare_za.py` itself does not touch `profile/` or `lumen.ini`.

## Setup steps

What `prepare_za.py` does, in order:

1. **Check.** When no `--exefs` is given, `tools/za_recon.py` unpacks an NSZ update to an NSP and extracts the update's Program ExeFS. `installer/za_check.py` then accepts the ExeFS only when `main` is an NSO whose first eight build id bytes are `B1F12FD919EAE86A` and `main.npdm` holds the title `0100F43008C44000`. No SHA-256 of your files is shipped; `za_check.write_local_expected` writes `expected-local.json` from your own ExeFS for the build step. The update's file name (version 393216 = 2.0.2) is checked by the caller.
2. **Extract.** `exefs/` is kept in the game folder. The RomFS comes from `tools/extract_game_romfs.py --game za`: it unpacks both NSZ files, merges the update's BKTR section onto the base with hactool and writes `romfs/romfs.bin` and `index.json` (`--romfs DIR` skips this with an extracted RomFS).
3. **Lift.** `recomp/gen.py --exefs exefs --out <work>\gen --patches recomp\patches-v202.txt`. The script says "about 5 minutes". The patch table holds one set so far, `fps60`.
4. **Copy.** `SDL3.dll`, `libopus-0.dll` and the shader translator `totk_xlate.exe` (+ `.id`) from the release's `bin\`; the first-start shader files from `shader-prep\` (a missing file only costs the warm-up, with a warning); `ooz` when you agreed.
5. **Compile and link** `lumen.exe` with `tools/build_game.py --game za --version v202` against the release's prebuilt `libtotkrt.a`, with the bundled llvm-mingw and `ninja.exe` (the arguments are `--gen`, `--out`, `--expected`, `--exefs`, `--romfs`, `--runtime-lib`, `--toolchain`, `--ninja`, `--deps`).
6. **Clean up.** The unpacked `*.unpacked.nsp` files in the work folder are deleted; `.lumen-ready` is written.

The shader warm-up runs at the game's first start (`runtime/boot.c`, with a progress window), not in this setup: `shader-prep/prepare_shaders.py` reads your own `arc/data.trpfs`, finds the shaders on `za-shader-list.bin` and runs `lumen.exe --prepare-shaders` (see [building.md](building.md), step 5).

Not done by `prepare_za.py`, unlike the inherited setup below: running `tools/exefs_patches.py` (mod code patches), writing `build-cache\rebuild.txt` (the rebuild after a mod change), `tools/make_romfs_patches.py`, the DLSS download, and the Switch system fonts. See [mods.md](mods.md) for what that means for mods.

## The inherited setup window

Everything from here to "Constraints" describes the setup window and CLI as the base project built them for its own game. Numbers (space, file counts, times) were measured there, not for Z-A.

`LumenRecast-Setup.exe` starts `python\pythonw.exe -m installer.gui` (`installer/launcher/launcher.c`, no console). The window asks for the base game, an update, `prod.keys`, an optional firmware folder, the game language and the install folder, then runs the steps below, resuming from the last finished one (`totk-install.json` in the install folder holds the release version, input hashes and finished steps; `%LOCALAPPDATA%\TotK Recomp\setup.json`, `$XDG_STATE_HOME/totk-recomp/setup.json` elsewhere, remembers the last paths, never the keys' contents).

1. **Check** before writing anything: an NSZ or XCZ input is unpacked first (below), the files open with the keys, the update is one of `installer/layout.py` `SUPPORTED` (by hash, as `tools/extract.py`; none of them is Z-A), the keys are new enough, enough space is free on the target disk (about 36 GiB at the peak of a first install of the base project's game), the CPU is at least x86-64-v2 (SSE4.2; with AVX2/FMA the faster `v3` build is used, otherwise the `v2` one), a Vulkan 1.3 GPU exists. Each failure is one clear message.
2. **Fonts** with Chinese, Korean or Traditional Chinese text and a firmware folder: extract the Switch system fonts from the firmware into `shared-fonts/` (MacNativeGames' `extract_shared_fonts.py`, which verifies every NCA layer and BFTTF header). Without a firmware folder the setup warns and goes on.
3. **Extract** ExeFS and RomFS into the install folder and verify the hashes.
4. **Lift** the ExeFS to C (`recomp/gen.py`, with that game's `recomp/patches-v121.txt` or `patches-v143.txt`) into a temp folder next to the installer. The mods' ExeFS patch files become patch sets first (`tools/exefs_patches.py`, status in `build-cache/exefs.status`); a file the tool refuses costs those patches, not the install. The patch files' writes into main's data go to `build-cache/exefs.data`, which the game stores into main at start; after the lift they are checked against the bytes the lifted code read as constants (`<gen>/main/folded.txt`, its jump tables).
5. **Compile** the generated C, `modules.c`, `romfs.c`, `patches.c` and `ov_zstd.c` (they bake the per-install layout, RomFS hashes and the game version's patch page) and link them with the prebuilt runtime library for the host's level (`libtotkrt.a` or `libtotkrt-v2.a`) into `lumen.exe` (`build_game.py --runtime-lib`).
6. **Prepare** (only when the runtime, the translator or the game version changed, not for a new lift) the RomFS patches and the shaders (`tools/make_romfs_patches.py`, `tools/prepare_shaders.py`, `lumen.exe --prepare-shaders`) in the install folder, then fold the shader cache's loose files into `shader-cache/shader-cache.pack` (`tools/pack_shader_cache.py`); `lumen.exe` reads the pack first and writes the translations it makes in play as loose files, and running the tool again with the game closed folds those in. The RomFS patches are written four times: `romfs-patches`, `romfs-patches-xbox`, `romfs-patches-xbox-label` and `romfs-patches-pc`; these are the base project's game's prompt overlays ([controls.md](controls.md)), not Z-A's. When the graphics driver crashes while building the shaders, `prepare_shaders.py` runs that part again without the variants it was building ([building.md](building.md)), and the setup finishes with a warning that names how many were left out.
7. **DLSS** (the window's tick box, on by default, or `--dlss`; Windows with an NVIDIA RTX GPU): download `nvngx_dlss.dll` from NVIDIA's own DLSS SDK repository (github.com/NVIDIA/DLSS, a pinned tag, NVIDIA RTX SDK license) into the install folder and check its size and SHA-256 (`steps.py`, `Dlss`). The release does not ship the library; NGX loads it from the folder of lumen.exe for `dlaa` and the DLSS modes. A DLSS library already in the folder (a newer one the player put there) is kept. Without an RTX GPU the step only logs and does nothing; a failed download warns, the game runs without DLSS, and the next run of the setup tries again.
8. **Clean up** the temp folder, except the generated C and the objects, and write `build-cache/rebuild.txt` in the install folder.

A cancelled or failed setup resumes from the last finished step (`totk-install.json`).

### Rebuilding for the mods

The generated C and the objects stay in the temp folder, so the next lift rewrites only the chunks whose C changed and Ninja recompiles only those: a new or edited code patch costs the lift and a few dozen chunks, not a full compile, and the shaders stay prepared.

`build-cache/rebuild.txt` holds the command that opens the setup window in its rebuild mode on the install folder (`installer/gui.py --rebuild <install folder>`, started through `python -c` so the release folder is on `sys.path` whatever the working folder), one argument per line. When an enabled mod has ExeFS patch files the build lacks, `lumen.exe` runs it at start and exits (`rebuild_if_needed` in the runtime); the window runs the setup on the folder at once and starts the game again when it succeeds. A failed or cancelled rebuild offers to start the game with the code it has; `build-cache/rebuild.skip` then keeps the same files from starting it again, until "Rebuild the game now" on the Mods tab. `[mods] mods_rebuild = off` turns it off. The rebuild needs the release folder the setup ran from: a moved or deleted release folder means running a setup again. A game folder made by `prepare_za.py` has no `rebuild.txt`.

### Command line

`installer/` (stdlib only; `installer/layout.py` maps the release folder and, in a repository, the dev toolchain):

```
python -m installer --base FILE --update FILE --keys FILE --lang CODE --dest DIR [--firmware DIR] [--root DIR] [--temp DIR] [--verify]
```

- On a folder with `totk-install.json` only `--dest` is needed; the game files only when the extraction must run again.
- `--firmware DIR` is the folder holding the firmware NCAs: an unpacked firmware, or the emulators' installed `Contents/registered` (the parent `Contents` folder works too). It is read only with Chinese, Korean or Traditional Chinese text, and only when `shared-fonts/` is not already in the install folder.
- stdout: one JSON event per line, types `start`, `plan`, `step` (started, done, skipped), `progress` (step, phase, done/total/unit), `space` (bytes needed and free on the install disk and the temp disk), `warning`, `error`, `end` (`installer/events.py`). Messages are ids with parameters; `installer/text/en.json` holds their English text. The human-readable log goes to `<temp>/logs/`.
- Exit codes: 0 done, 1 failed, 2 bad command line, 3 cancelled. The window cancels with Ctrl+Break to the installer's process group.
- Each step records a key over its inputs (runner.py). A step with the recorded key and intact output is skipped, so resume and update are one rule; output kept from another release is re-hashed first.
- Window (`python -m installer.gui`, `installer/gui.py` draws, `installer/guilogic.py` decides): form, step list with progress, space line, collapsible log, Cancel (Ctrl+Break to the CLI's process group, then it waits for the exit), finish screen with Open folder. English, Russian, Brazilian Portuguese or Simplified Chinese, chosen from the Windows display language (zh-CN and zh-SG give Chinese; the Traditional Chinese regions give English), switchable in the window; every sentence is an id in `installer/text/<en|ru|pt-BR|zh-Hans>.json`. A Chinese window still starts with English as the game language, because Chinese game text needs the Switch shared fonts, which the setup extracts only from a firmware folder. `--selftest [--shots DIR]` builds every screen in every language and closes itself. The window is not stretched on a display whose scale is the system DPI: `installer/dpi.py` makes the process system DPI aware before Tk starts, Tk then draws the fonts at the display's scale and `dpi.px` sizes the paddings and wrap widths with it; the launcher does the same for its error box.
- `tests/installer_gui_test.py`: event model, form, catalogs, cancel, the display scale, the self-closing window and one end-to-end run of the CLI in `--verify` mode (it needs `build/install-test` and an extracted game of the base project; see its docstring). `tests/installer_test.py`: bookkeeping with fake steps. `tests/installer_e2e.py`: a dev-mode run with the files of `config.local.toml`.

## Release layout

The unpacked release; `tools/make_release.py` assembles it and `--zip` packs it:

```
LumenRecast.exe       the launcher (launcher-lumen/: Dear ImGui over DirectX 11); --prepare runs installer/prepare_za.py
installer/            prepare_za.py and za_check.py (Z-A), and the inherited window: steps, CLI, en/ru/zh-Hans text catalog
python/               Python 3.14.9 embeddable + numpy, lz4, cryptography, cffi, pycparser (+ tkinter for the window)
recomp/, tools/       the lifter and the build, extraction and shader scripts the steps run (copied from the repo)
games/                the game profiles (games/za: ids and version values, no game data)
shader-prep/          Z-A's first-start shader warm-up: prepare_shaders.py, ooz_fetch.py, za-shader-list.bin
llvm/                 llvm-mingw, x86_64-only subset (Apache-2.0 with LLVM exception; mingw-w64 parts permissive)
runtime/              libtotkrt.a, libtotkrt-v2.a and the headers the generated code and modules.c/romfs.c/patches.c
                      include
bin/                  totk_xlate.exe (+ totk_xlate.id), hactool.exe, SDL3.dll, libopus-0.dll, ninja.exe
data/                 shader_list.tsv (for Z-A only a comment line: the list of the base project's game is not used);
                      pgo-<ver>.profdata + .json when an execution profile exists (building.md, "Profile-guided build")
THIRD_PARTY_NOTICES.md
lumen.ini.example, VERSION  the default ini; the release string (the repository's VERSION plus the commit)
```

- SDL3 comes from the upstream release, not MSYS2: MSYS2's DLL imports the LGPL libiconv.
- Every bundled third-party piece gets a row in `THIRD_PARTY_NOTICES.md`.
- The release contains no code, data, text or assets of the game; `make_release.py` runs `tools/check_content.py` over the folder before it finishes. The execution profiles name lifted functions by address (`f_<address>`) and hold branch counts and control-flow hashes of the generated C. For Z-A the builder also checks that the files `prepare_za.py` needs are in the folder and that the bundled Python imports its modules (`check_bundle_za`).

## Switch system fonts

Simplified Chinese, Traditional Chinese and Korean text needs the Switch system fonts (`0-standard.bfttf` and the other nn::pl shared fonts). The base project's game does not ship them, and without them it exits before its first frame in those languages (`rt_fatal` in `runtime/ov_system.c`). Whether Z-A needs them in the same way, and which languages it offers, is not verified. Supply them from your own console, in either way:

- Give the inherited setup the firmware folder (`--firmware DIR`, or the window's firmware field); the Fonts step extracts them to `shared-fonts/` in the install folder.
- Run `python tools/extract_fonts.py --firmware <dir>` with `.venv-py314` and the keys from `config.local.toml`, or point `TOTK_SHARED_FONTS` at a folder that holds the extracted fonts.

## Linux release

`tools/make_release_linux.py` builds the same setup for Linux and packs it as `LumenRecast-Setup-x86_64.AppImage` (the static type-2 runtime: no libfuse2 needed on the host). The player makes it executable and starts it; on a Steam Deck, from Desktop Mode. It packs the inherited setup window, not `prepare_za.py`, and has not been checked with Pokémon Legends: Z-A. The command-line setup needs the desktop session's display (`DISPLAY` or `WAYLAND_DISPLAY`) because preparing the shaders opens a window; the check step fails at once without it. Building the release also needs `make` and `pkg-config`. The bundled Tcl/Tk 9.0.4 is rebuilt with Xft against the sniper sysroot so Russian text uses system TrueType fonts. The setup builds the game into the folder they pick, as on Windows, and the game is `totk` there with `libSDL3.so.0` beside it. The folder inside the AppImage:

```
AppRun                starts python/bin/python3 -m installer.gui (no bytecode written into the read-only mount)
totk-setup.desktop, totk-setup.png
installer/, recomp/, tools/, data/, licenses/, THIRD_PARTY_NOTICES.md, lumen.ini.example, VERSION   as on Windows
python/               python-build-standalone 3.14 (with tkinter) + the installer's packages; a .pth puts the folder,
                      tools/ and recomp/ on sys.path
llvm/                 LLVM 23 (clang, lld, llvm-ar) and llvm/sysroot: the files of the Steam Runtime 3 "sniper" SDK the
                      game's compile and link read (about 130 files)
runtime/              libtotkrt.a, libtotkrt-v2.a, headers, the install-side sources, totk.png; deps/ with the Vulkan
                      headers, VMA and a static zstd
bin/                  totk_xlate, hactool, ninja, libSDL3.so.0
```

- What we compile is built against the sniper sysroot (glibc 2.31): the game, hostcheck, hactool and the translator need no newer glibc. The game links Opus, libvpx, zstd and libstdc++ statically and needs only glibc, the system's Vulkan loader and the SDL3 beside it. The setup itself needs glibc 2.34 (Ubuntu 22.04, Debian 12, Fedora 35, SteamOS 3): the official LLVM binaries and the `cryptography` wheel are built against it. `make_release_linux.py` checks every ELF file in the folder against that floor (`check_glibc`), and the setup's check step stops with one message on an older system.
- The setup's temp folder is `.setup-temp` inside the install folder (`--temp` changes it): the AppImage is mounted read-only, and a Steam Deck's `/home` is often too full for the generated C while the game goes to the SD card.
- The game keeps Mesa's shader cache in `mesa-cache` beside `totk` unless `MESA_SHADER_CACHE_DIR` is set, for the same reason: RADV fills its default folder in `~/.cache` up to 1 GB.
- The window follows `LANG` for English or Russian, cancels through SIGTERM to the CLI's process group (the CLI handles it as Ctrl+Break on Windows) and opens the finished folder with `xdg-open`.
- Requirements beyond Windows': Linux 6.7 or later (the write watch, [building.md](building.md)) and glibc 2.34.
- Building the release needs one game version extracted and lifted (`tools/extract.py`, `recomp/gen.py`): the runtime library includes the generated `layout.h`, whose shared part (`MOD_COUNT`, `MOD_MAIN_BASE`) is the same for every version. `tools/make_release.py` takes `generated/v202`, else `generated/v121`, else `generated/v143`.

## Constraints

- The installer steps contain no Win32 calls; only the window's DPI awareness (`installer/dpi.py`) is Windows-only, and it does nothing elsewhere. Linux runs the same steps with its own compiler ("Linux release").
- The keys file path is passed to the tools; key values never appear in the UI, logs or files.
- The inherited window is a front end over the CLI (`python -m installer --base ... --update ... --keys ... --lang ... --dest ...`), which prints one JSON progress event per line. Tests and CI use the CLI.
- Paths may hold any Unicode characters (a Cyrillic user name puts the temp and install folders under it). Every exe the setup runs or builds reads its arguments and paths as UTF-8 through an `activeCodePage` manifest: hactool (our patch, [building.md](building.md)), lumen.exe (`runtime/totk.rc`), ninja (upstream). The Python steps write their files and logs as UTF-8, and `build_game.py` quotes paths with spaces on its Ninja command lines.
- A game file whose data fails its hash checks or ends early stops the inherited setup with `check.input_damaged`, which names the file and asks to copy it again (`extract.DamagedFile`). A failed merge checks the base Program NCA alone to tell which file is damaged.
- Unsigned exe: SmartScreen warns on first start.
- NSZ and XCZ input (game files compressed by the nsz tool: NCAs stored as NCZ, their sections decrypted and compressed with zstd): the inherited check step tells them by their content, not their name (an NSP or XCI holding NCZ files). It unpacks each into `<temp>/unpacked/<base|update>.nsp` (`tools/ncz.py`), an NSP of the NSZ's files or of the XCZ's secure partition, and the extraction reads that. Unpacking encrypts the sections again, so every NCA comes back byte for byte, and checks each against the hash its name carries; a mismatch is `check.input_damaged`. It needs the unpacked size free in the temp folder (checked first), and an interrupted setup reuses a finished NSP of the same file. The extract step deletes the folder when it is done. An XCZ update is refused like an XCI one. `prepare_za.py` unpacks through `tools/za_recon.py` and takes NSZ or NSP files (it names no XCI or XCZ input); it deletes the unpacked NSPs at the end.

## Later

- Re-warm the driver cache on start after a move, GPU or driver change.
- Per-monitor DPI in the setup window: Tk 9 has none, so a display whose scale differs from the primary one still gets the window stretched.
