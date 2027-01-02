# Installer

A public release that turns the player's own game files into a playable Pokémon Legends: Z-A folder (version 2.0.2). The release carries no game data and no code derived from the game: the setup builds the game on the player's machine. The setup and its tools stay outside the game folder; only its work files (`prepare-work\`) go inside it unless `--work` names another place.

The setup is `installer/prepare_za.py`. It has no window of its own; the Lumen Recast launcher runs it from its setup screen (or from `LumenRecast.exe --prepare`), writes its output to `logs\prepare.log`, shows the progress and, when it fails, why it stopped, and passes its exit code on. The description below comes from reading its code.

## What the player does

1. Downloads the release archive from GitHub Releases and unpacks it anywhere. The release folder holds `LumenRecast.exe` (the launcher, `launcher-lumen/`).
2. Starts `LumenRecast.exe`. While the game is not installed, its main button reads "Установить игру" (Install the game) and opens the setup screen (the same screen opens from "Установить заново" later). On it the player picks, with buttons:
   - the base game (NSP, NSZ or XCI, title `0100F43008C44000`) and the 2.0.2 update (NSP or NSZ, title `0100F43008C44800`); an NSZ is unpacked by the setup itself;
   - their `prod.keys` (read by the tools, never printed);
   - the setup screen always builds into `build\lumen-prepare` of the release folder, where the launcher looks for the game; another output folder (`--out`) is a command-line option of `--prepare` only.
3. The screen checks each pick (file type, size, the NSP/XCI header; for `prod.keys`, that it holds the key names; the values are never shown) and writes what is wrong in the launcher language under the field. "Установить" starts the setup with a progress bar, the time passed and a cancel button; the window can be closed, which stops the setup. A failure shows its reason in the launcher language and a button that opens `logs\prepare.log`. The ooz download is a checkbox, off by default.
   The command line does the same without a window: `LumenRecast.exe --prepare --base <game> --update <update> --keys <prod.keys> [--out DIR]` runs the bundled `python\python.exe installer\prepare_za.py --root <release folder>` with the same arguments, without a console window. The launcher asks, in a dialog (skipped once `build\lumen-prepare\ooz\ooz.pyd` exists; with another `--out` it asks every run), whether the Oodle decompressor ooz (GPLv3, not shipped) may be downloaded from PyPI for the shader warm-up (`pyooz 0.0.8`, hash-checked); a yes adds `--ooz-consent`.
4. Waits for the setup, one time. It exits with a code the launcher passes on: 0 ready, 1 the ExeFS is missing or unreadable (also a file missing from `bin`, or the bundled Python not starting), 2 the game is not 2.0.2 (the message names the file, the expected build id and the one found), 3 lifting or `build_game.py` failed, 4 extracting the ExeFS or RomFS failed, 5 the PC or folder cannot hold the setup (no AVX2, a folder that cannot be written, less than about 20 GB free, or 3 GB when the RomFS is already extracted; or another setup or update is running in the same release folder).
   A setup that failed or was cancelled leaves its unpacked NSPs in the work folder: the next one takes the whole ones again and asks for that much less free space, and deletes the unfinished files.

To update Lumen Recast, unpack the new release over the old folder, open the launcher and press "Установить заново" (pick the three files again; the setup does not remember them): the game folder and its `profile` stay. Until then the launcher says that the game was built by another version (`.lumen-ready` holds the `VERSION` of the release that built it) and still starts it. Before the first start of a new build the launcher copies the saves to `profile\backups` and never removes older copies.
5. Plays `lumen.exe` from the output folder. Keep your source files for Reinstall after a release changes the runtime.

The game folder after a successful run (`prepare_za.py` writes `.lumen-ready` last, only after the build succeeded, so an old `lumen.exe` left in the folder never counts as ready):

```
<game folder>/
  lumen.exe, SDL3.dll, libopus-0.dll, totk_xlate.exe, totk_xlate.id, and the runtime's other files from build_game.py
  romfs-index.bin
  romfs-places-xbox/              the move diamonds for a pad played by label (only with ooz; controls.md)
  exefs/                         the 2.0.2 ExeFS: main, main.npdm, rtld, sdk
  romfs/                         romfs.bin and index.json: the base game with the update merged
  expected-local.json            SHA-256 of the modules of your own ExeFS (made on your machine, never shipped)
  tools/prepare_shaders.py, data/za-shader-list.bin   the first-start shader warm-up (only with ooz)
  ooz/ooz.pyd                    only when you agreed to the download
  pipeline-keys-starter.bin      the starter pipeline keys
  prepare-work/                  the setup's work files (the lifted code)
  .lumen-ready
```

`lumen.ini`, `profile/` (saves), `mods/`, `logs/` (`totk.log` of the last run, `totk.1.log` to `totk.4.log` before it; the log keeps the base project's name) and the shader caches are created when the game runs.

## Updating the port

Running `prepare_za.py` again on the same folder reuses `exefs/` when its files have the hashes of the checked 2.0.2 ExeFS (a folder left by a stopped copy is replaced) and `romfs/` when `romfs/index.json` is there, skips the lift when a lifted folder is given (`--gen`) or `prepare-work\gen\layout.json` is already there, rebuilds `lumen.exe`, and writes `.lumen-ready` after the build. Saves and settings survive a rebuild by code reading (not run): `prepare_za.py` deletes only `exefs/`, `romfs/` (unfinished extraction), its lifted `gen`, `.lumen-ready` and the unpacked NSPs, and `tools/build_game.py` only rewrites the build output and `romfs-patches*`; neither names `profile/`, `lumen.ini` or `totk.ini`. The same holds for the updater ([updater.md](updater.md)), which never touches them.

## Setup steps

What `prepare_za.py` does, in order:

1. **Check.** When no `--exefs` is given, `tools/za_recon.py` unpacks an NSZ update to an NSP and extracts the update's Program ExeFS. `installer/za_check.py` then accepts the ExeFS only when `main` is an NSO whose first eight build id bytes are `B1F12FD919EAE86A` and `main.npdm` holds the title `0100F43008C44000`. No SHA-256 of your files is shipped; `za_check.write_local_expected` writes `expected-local.json` from your own ExeFS for the build step. The update's file name (version 393216 = 2.0.2) is checked by the caller.
2. **Extract.** `exefs/` is kept in the game folder. The RomFS comes from `tools/extract_game_romfs.py --game za`: it unpacks both NSZ files, merges the update's BKTR section onto the base with hactool and writes `romfs/romfs.bin` and `index.json` (`--romfs DIR` skips this with an extracted RomFS).
2a. **DLC (optional).** With `--dlc DLC.nsp|.nsz`, `tools/za_dlc.py` reads the Mega Dimension DLC (data id `0100F43008C45002`) from your own dump: it picks the Data NCA of that id, decrypts it with the title key from the dump's common ticket, checks the NCA's FS header hash and all six IVFC levels, and writes the RomFS files (one empty `keyfile.dat`) to `aoc/0100f43008c45002/` beside `romfs/`, with `aoc/dlc-report.json`. Nothing is made without your file. A failure (another DLC, no ticket, a missing key, a damaged file) does not stop the setup: the game is built without the DLC and `logs/prepare-dlc.txt` says why. `--dlc-only --dlc FILE --keys prod.keys` adds the DLC to a ready game folder later, without a rebuild. The runtime (`runtime/aoc.c`) tells the game it owns the DLC only when that folder holds `keyfile.dat`; `aoc = 0` in `lumen.ini` turns it off. The launcher passes `--dlc FILE` from its command line; it has no row for the file on the setup screen yet.
3. **Lift.** `recomp/gen.py --exefs exefs --out <work>\gen --patches recomp\patches-v202.txt`. The script says "about 5 minutes". The patch table holds one set so far, `fps60`.
4. **Copy.** `SDL3.dll`, `libopus-0.dll` and the shader translator `totk_xlate.exe` (+ `.id`) from the release's `bin\`; the first-start shader files from `shader-prep\` (a missing file only costs the warm-up, with a warning); `ooz` when you agreed. Without `ooz` the script and the list are taken out again: the game would start them and report a failed preparation at every start.
5. **Compile and link** `lumen.exe` with `tools/build_game.py --game za --version v202` against the release's prebuilt `libtotkrt.a`, with the bundled llvm-mingw and `ninja.exe` (the arguments are `--gen`, `--out`, `--expected`, `--exefs`, `--romfs`, `--runtime-lib`, `--toolchain`, `--ninja`, `--deps`).
6. **Move places.** With ooz, `tools/make_za_places.py` writes `romfs-places-xbox/` from your own RomFS and mods ([controls.md](controls.md)); the launcher renews it before a start when mods or the language changed. A failure does not stop the setup.
7. **Clean up.** The unpacked `*.unpacked.nsp` files in the work folder are deleted; `.lumen-ready` is written.

The shader warm-up runs at the game's first start (`runtime/boot.c`, with a progress window), not in this setup: `shader-prep/prepare_shaders.py` reads your own `arc/data.trpfs`, finds the shaders on `za-shader-list.bin` and runs `lumen.exe --prepare-shaders` (see [building.md](building.md), step 5).

Not done by `prepare_za.py`: building mod code patches into the game (`tools/exefs_patches.py`), the RomFS patches (`tools/make_romfs_patches.py`), the DLSS download and the Switch system fonts. See [mods.md](mods.md) for what that means for mods.

## Release layout

The unpacked release; `tools/make_release.py` assembles it and `--zip` packs it:

```
LumenRecast.exe       the launcher (launcher-lumen/: Dear ImGui over DirectX 11); --prepare runs installer/prepare_za.py
installer/            prepare_za.py and za_check.py and config-keys.txt (setting names for reports)
updater/              update client, folder lock and update-pubkey.txt
ru-patcher/           builds the translation mod locally
python/               Python 3.14.9 embeddable + numpy, lz4, cryptography, cffi, pycparser, fontTools, Pillow (+ tkinter)
recomp/, tools/       the lifter and the build, extraction and shader scripts the setup runs (copied from the repo)
games/                the game profiles (games/za: ids and version values, no game data)
shader-prep/          Z-A's first-start shader warm-up: prepare_shaders.py, ooz_fetch.py, za-shader-list.bin, pipeline-keys-starter.bin
llvm/                 llvm-mingw, x86_64-only subset (Apache-2.0 with LLVM exception; mingw-w64 parts permissive)
runtime/              libtotkrt.a, libtotkrt-v2.a and the headers the generated code and modules.c/romfs.c/patches.c
                      include; liblumen_rt.a when the release was made with --rust (rust/README.md)
bin/                  totk_xlate.exe (+ totk_xlate.id), hactool.exe, SDL3.dll, libopus-0.dll, ninja.exe
data/                 shader_list.tsv (for Z-A only a comment line: the list of the base project's game is not used);
                      pgo-<ver>.profdata + .json when an execution profile exists (building.md, "Profile-guided build")
licenses/             the licence texts of the bundled components (listed in THIRD_PARTY_NOTICES.md)
LICENSE, THIRD_PARTY_NOTICES.md
lumen.ini.example, VERSION  the default ini; the release string (the repository's VERSION plus the commit)
```

- SDL3 comes from the upstream release, not MSYS2: MSYS2's DLL imports the LGPL libiconv.
- Every bundled third-party piece gets a row in `THIRD_PARTY_NOTICES.md` and its licence text in the release; `make_release.py` stops on a gap (`license_problems`; `tests/release_licenses_test.py` tests it).
- The release contains no code, data, text or assets of the game; `make_release.py` runs `tools/check_content.py` over the folder before it finishes. The execution profiles name lifted functions by address (`f_<address>`) and hold branch counts and control-flow hashes of the generated C. For Z-A the builder also checks that the files `prepare_za.py` needs are in the folder and that the bundled Python imports its modules (`check_bundle_za`).

## Switch system fonts

The game asks for the console's shared fonts at start (`nn::pl`, `0-standard.bfttf` and the others) and stops without them (`rt_fatal` in `runtime/ov_system.c`). When the game folder has neither `shared-fonts/` nor `shared-fonts-fallback/`, `prepare_za.py` makes stand-ins in `shared-fonts-fallback/` from the PC's Windows fonts (`tools/make_fallback_fonts.py`), and the launcher points the game at them. They stay on the player's PC. To use the console's own fonts, run `python tools/extract_fonts.py --firmware <dir>` with `.venv-py314` and the keys from `config.local.toml`, and put them into `shared-fonts/` or set `TOTK_SHARED_FONTS`.

## Constraints

- The keys file path is passed to the tools; key values never appear in logs or files.
- Paths may hold any Unicode characters (a Cyrillic user name puts the work and game folders under it). Every exe the setup runs or builds reads its arguments and paths as UTF-8 through an `activeCodePage` manifest: hactool (our patch, [building.md](building.md)), lumen.exe (`runtime/lumen.rc`), ninja (upstream). The Python steps write their files and logs as UTF-8, and `build_game.py` quotes paths with spaces on its Ninja command lines.
- NSZ input is unpacked through `tools/za_recon.py` and `tools/ncz.py` (`prepare_za.py` accepts NSZ or NSP for either input and XCI for the base game); the unpacked NSPs are deleted at the end.
- Unsigned exe: SmartScreen warns on first start.

## Later

- Re-warm the driver cache on start after a move, GPU or driver change.
