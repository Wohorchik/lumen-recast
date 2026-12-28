# Lumen Recast

**English** | [Русский](README.ru.md)

A PC port of *Pokémon Legends: Z-A* (Nintendo Switch, version 2.0.2). The game's ARM64 code is statically recompiled to a native Windows x86-64 program, and its NVN graphics calls run on Vulkan. The port grows out of totk-pc-recomp and uses code and design from the LAS Recomp, MacNativeGames and other projects listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

[![CI](https://github.com/wohorchik/lumen-recast/actions/workflows/ci.yml/badge.svg)](https://github.com/wohorchik/lumen-recast/actions/workflows/ci.yml)

**Windows only. Linux is not supported and has not been tested.**

**Status: Preview, in development. Unofficial project, not affiliated with Nintendo, Game Freak or The Pokémon Company.** This repository holds the sources. The launcher and setup (`LumenRecast.exe`, no game files in it) is built from these sources by `tools/make_release.py`; the Preview is on the [Releases](https://github.com/wohorchik/lumen-recast/releases) page as `v0.3.13-preview` (`LumenRecast-Preview.zip`, marked as a pre-release).

## The Preview and this source tree

The downloadable Preview, `v0.3.13-preview` (9 December 2026), is **older than the sources here**. The lists below describe the current `master`; to get what is newer you have to build from source.

Not in the downloadable Preview:

- DLSS Quality, Balanced and Performance on a smaller 3D scene (in the Preview only DLAA does anything), internal resolution, DLSS Frame Generation, FSR 3.1, ultrawide, small object distance;
- frame limits above 60;
- remapping keys and buttons, Xbox button prompts for Z-A, prompts that follow the gamepad, move diamonds for a pad played by label;
- save import from a ZIP or from JKSV, Checkpoint and emulator folders, the lock that allows one game per save profile;
- one merged file index for mods that change archived files, the DLC step of the setup, problem reports, the update button.

## Features

- **60 fps.** The game's own 30 fps mode is raised to 60 (`fps_limit` 30 or 60, switchable while the game runs). Limits of 90, 120 and 144 are experimental: turn on “Above 60 FPS” in the menu (F1), Game tab.
- **Picture.** DLAA is on by default when `nvngx_dlss.dll` is present (it is not shipped, see below). DLSS Quality, Balanced and Performance draw a smaller 3D scene; they are new and lightly tested. The internal resolution can be set from 1280x720 to 7680x4320 (`za_res`). Small objects (rocks, pots) can appear farther away than the game shows them: choose "Small object distance" 2x, 3x or 4x in the F1 menu (Screen tab) or set `prop_distance` in `lumen.ini`, then restart the game. Off (1x) by default; costs some frame rate. The real buildings of Lumiose can be kept farther away too, in place of the simple far models: "Detailed building distance" 1.5x, 2x or 3x in the same tab, or `building_distance`. Off by default, experimental; costs memory.
- **Settings search.** The menu (F1) finds a setting by words in English or Russian: type after clicking the field or pressing Ctrl+F, or press ZL on a gamepad for the on-screen keyboard.
- **Experimental, off by default.** DLSS Frame Generation (RTX 40 series or newer, with NVIDIA's Streamline files that you add yourself), FSR 3.1 instead of DLSS (`scene_upscaler = fsr3`, tried on NVIDIA only), HDR output and ultrawide. HDR and ultrawide are not confirmed in play. See [docs/settings.md](docs/settings.md) and `lumen.ini.example`.
- **Mouse, keyboard and gamepad.** Mouse camera with adjustable sensitivity, remapping of keys and gamepad buttons, Nintendo or Xbox button layouts, and button prompts for Nintendo, Xbox, PlayStation or keyboard that can follow the gamepad in use ([docs/controls.md](docs/controls.md)). The gamepad waits while another program is in front (`pad_background = 1` to keep it playing). The drawn prompts need the Oodle decompressor, which the setup downloads only if you agree.
- **Photos.** A picture taken in the game's photo mode is saved as a PNG in `screenshots/` next to `lumen.exe`.
- **Russian language.** `ru-patcher/` builds a Russian mod from your own RomFS, with Cyrillic menu fonts.
- **Mods.** Replacement-file (RomFS) mods for Switch emulators are loaded from the `mods` folder, and the menu can switch them on and off and set their order. Mods that change the same archived files get one merged file index ([docs/mods.md](docs/mods.md)). Mods that patch code do not work.
- **Saves.** Several save slots; import from a folder, a ZIP or a single `main` file (JKSV, Checkpoint, Ryujinx, yuzu and Eden layouts) and export to a ZIP. A copy is made before an import and before the first start of a new build. Only one game runs on a save profile at a time ([docs/saves.md](docs/saves.md)).
- **DLC.** The setup can unpack your own Mega Dimension DLC, for now only from the command line (`--prepare ... --dlc <file>`). Not tested in depth ([docs/installer.md](docs/installer.md)).
- **Problem reports.** After a crash or a hang, or from the "Сообщить о проблеме" button, the launcher builds a report ZIP on your PC. It sends nothing. Memory dumps are written only if you switch them on.
- **Updates.** The launcher has a button that checks for, installs and undoes updates ([docs/updater.md](docs/updater.md)). It is not enabled yet: the repository holds no signing key, so it only points to the Releases page.

## Compatibility

**Tested on one PC only:** NVIDIA GeForce RTX 5060 Ti, AMD Ryzen 7, Windows 11, game version 2.0.2. Wild zones and wild battles have been played there.

**Not tested:** AMD and Intel graphics, Intel processors, Windows 10, long play sessions, a full playthrough, the DLC.

**Known limits:**

- Windows only.
- The launcher and the setup screen are in Russian and English: they follow the Windows display language (Russian, else
  English) or the language picked in the settings.
- Online and local wireless play do not work.
- Short stutters can happen when the game shows something for the first time and its shaders are not ready yet.
- Above 60 fps is experimental; battles can slow down, and some scenes are not tested ([docs/za-frame-timing.md](docs/za-frame-timing.md)).
- AMD and Intel graphics are untested; the port is only known to run on NVIDIA.
- Mods that patch the game's code do not work.

**Needed:** a processor with AVX2 (x86-64-v3), a graphics card with a current Vulkan 1.3 driver, and about 20 GB of free
space for the setup.

## What this repository does not contain

- **No game files.** No base game, updates, DLC, RomFS, ExeFS, keys, firmware, or game fonts. (The bundled Roboto font is a third-party font; see THIRD_PARTY_NOTICES.md.) You need your own legally obtained copy of the game and your own keys.
- **No message files from the game and no third-party translation packs.** `ru-patcher/` builds the Russian language mod on your PC from your own RomFS. It does carry a Russian translation of the game's text (some names and codes in it stay in Latin letters), built on the Russian machine translation by Larich_D (reworked and extended in this project), font skeletons with our own Cyrillic glyphs, Cyrillic outlines of Roboto Condensed (Apache-2.0) that are added to your own copy of the game's menu fonts, and two button pictures; the Latin glyphs are taken from your game's fonts. A third-party pack of translated menu pictures is optional and is not included (its licence is unknown).
- **No generated code.** `generated/` holds C that the recompiler lifts from the game's code. It is produced on your machine from your files and is never published.
- **No shader caches, no texture packs, no captured saves, profiles, logs or input recordings.** The only shader data is in `shader-prep/`: a list of shader code hashes with their bind state, and a starter set of pipeline keys (pipeline states and shader ids). That is metadata, no game code (`tools/check_content.py` accepts only those two shapes); the port uses them to prepare shaders and pipelines from your own files.
- **No NVIDIA DLSS runtime** (`nvngx_dlss.dll`). The DLAA code declares NVIDIA's NGX interface (`runtime/vk_dlaa.c`), but the DLL is not shipped. It has to come from NVIDIA separately.

## Layout

| Folder | Contents |
|---|---|
| `recomp/` | The recompiler: reads the game's ExeFS and writes C code (`gen.py`, lifter, SIMD lowering, layout). |
| `runtime/` | The host runtime: Horizon OS services, NVN to Vulkan renderer, audio, input, the in-game menu, and the upscaling passes. |
| `launcher-lumen/` | Lumen Recast launcher, `LumenRecast.exe` (Dear ImGui, DirectX 11): settings screen and start. Writes `lumen.ini` and starts the game. |
| `installer/` | The setup screen of `LumenRecast.exe` (or `--prepare`): checks the game version, builds the game from your files. |
| `ru-patcher/` | Builds the Russian mod from your own RomFS (`make-russian.bat`). |
| `shader-prep/` | Prepares shaders and pipelines from your own files at the first start. |
| `updater/` | Updates an installed copy from a signed GitHub release. |
| `tools/` | Extraction, build and check scripts. `tools/vendor/` holds unmodified upstream code (MacNativeGames, Ryujinx), see its licence files. `tools/xlate/` is the shader translator. |
| `games/za/` | The game profile (ids and version values, no game data). |
| `tests/` | Tests for the recompiler, the runtime helpers and the extraction tools. |
| `docs/` | Build, architecture and user notes. |

## Building

The steps are in [docs/building.md](docs/building.md). In short:

1. Install MSYS2 UCRT64 (or use the llvm-mingw toolchain the scripts fetch).
2. Create the Python environments that `docs/building.md` describes.
3. Point `config.local.toml` (copy `config.example.toml`) at your own game files and keys. This file is ignored by git.
4. Run the extraction and recompile steps. They write everything under `build/` and `generated/`.

CI (the badge above) runs the repository checks and tests and builds the launcher and the whole runtime without any game file. It does not run the game. Branch and test rules are in [CONTRIBUTING.md](CONTRIBUTING.md).

This README has not been verified as a complete build from a clean clone. The steps above are the ones `docs/building.md` describes; check them against that file before you rely on them.

## Licence

Code written for this project and the upstream code it builds on are under the MIT licence (see [LICENSE](LICENSE)). Third-party components keep their own licences and copyright notices, listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Issues and contributions

Never attach game files, keys (`prod.keys`, `title.keys`), dumps, RomFS or ExeFS contents, shader or driver caches, or generated code to issues or pull requests. Logs are fine; read them first and remove personal paths. `python tools/check_content.py` flags such files; run it before a commit. You must own a legal copy of the game; this project does not help to obtain one.

## Disclaimer

Lumen Recast is an unofficial fan project. It is not made, endorsed or supported by Nintendo, Game Freak, The Pokémon Company or Creatures Inc. *Pokémon* and *Pokémon Legends: Z-A* are trademarks of their owners. You must own a legal copy of the game to use this software with it. The game, keys and firmware are not included.

## Moving saves to a new version

The button names are those of the current sources; in the 0.3.13 Preview the import button is «Импорт сохранения».

Saves live in `build\lumen-prepare\profile` inside the Lumen Recast folder (other slots in `build\lumen-prepare\saves`). Unpacking a new version over the old folder keeps them; then open the launcher, press «Reinstall» and pick the game, the update and `prod.keys` again, or the game stays the old build. If you unpack it into a new folder:

1. Install the game in the new version, close the game.
2. In the launcher's settings, find the save slots. If the list is empty, type a name and press «Новый слот», then «Сделать активным».
3. Press «Импорт из папки» twice and pick `build\lumen-prepare\profile` of the old folder. Repeat into another slot for each further slot.
4. Press «Сохранить и назад».

Do not delete the old folder until you have seen your save in the new one. Before a new build first starts, the launcher also copies the saves to `profile\backups`; these copies are listed under «Копии» and can be restored there.

## Updating from an older build

Settings written by an older build still work: `lumen.ini` is copied from `totk.ini` once, `LUMEN_*` environment variables are aliases of the old `TOTK_*` ones.

