# Mods

Lumen Recast loads the mods players make for the Switch emulators (Ryujinx, yuzu and its forks): replacement game files in a `romfs` folder and code patches (`.ips`, `.pchtxt`). No mod ships with the port.

The mod loader (`runtime/mods.c`, `runtime/romfs.c`) looks for the title id of Pokémon Legends: Z-A, `0100F43008C44000`. It has been used with the Russian translation mod on one PC; other Z-A mods have not been tested. UI and other archives of Z-A sit in `arc/data.trpfs` (see [controls.md](controls.md), PC button prompts), so which mods can work through replaced RomFS files is not verified.

## Install a mod from a .zip

In LumenRecast open **Настройки** → **Моды** (**Mods**), choose **Install a mod from .zip** and pick the archive. The
launcher shows what it will install and asks before anything is written. The texts follow the settings menu language.

- The folder that holds `romfs` / `exefs` (or `atmosphere`, `contents`) becomes the mod's folder in `mods`: extra folders
  around it are dropped. An archive with several mods gets one check box each.
- A mod with the same folder name is replaced only when you tick **Replace**.
- Nothing is installed from an archive with a path that leaves the mod's folder, a link, or two entries for one file.
  Windows programs and scripts (`.exe`, `.dll`, `.bat`, ...) are listed and left out.
- At most 16 GB unpacked. `.7z`, `.rar` and archives with a password: unpack them by hand, as below.
- Close the game first. The files are unpacked into `mods-staging` beside `mods` and moved into place at the end, so a
  cancelled or failed install changes nothing.

## Install a mod by hand

1. Open the settings menu (F1, Esc, or Minus and Plus together on a controller), go to the Mods tab and choose
   **Open mods folder**. That is the `mods` folder next to `lumen.exe`; the menu creates it when it is missing.
2. Make one folder per mod in it and unpack the mod's archive into that folder. The mod's own folders (`romfs`,
   `exefs`) must sit directly inside the mod's folder:

   ```
   mods\
     My file replacements\
       romfs\
         ...
     My code patch\
       exefs\
         patch.pchtxt
   ```

   An archive laid out for a Switch SD card or an emulator works as it is. Inside the mod's folder the port also finds
   `atmosphere\contents\0100F43008C44000\romfs`, `contents\0100F43008C44000\romfs` and `0100F43008C44000\romfs`, the
   same places for `exefs`, and `atmosphere\exefs_patches\<name>\` for code patches.
3. Start the game. A mod that patches the game's code does not work yet (see Code patches below).
4. Open the Mods tab to check the mod. Each row says how many game files the mod replaces and adds, and why a part of it is not used.

## Order and switches

The Mods tab lists every folder in `mods`. Select a mod and press A or Enter to switch it on or off. The top face button
or Ctrl+Up moves it up, the left face button or Ctrl+Down moves it down. When two mods change the same file, the
higher one wins; the lower mod's row says how many of its files the higher one covers. Changes apply after a restart.

The menu saves the order and the switches in `lumen.ini`, under `[mods]`, by folder name: `mods_order` and
`mods_disabled`. A folder the list does not name yet, such as a new or renamed one, goes below the named ones.

### Mods that change the same files

Two mods that edit the same game file do not combine: the higher one wins the whole file. A merged mod made by a tool of the emulator community can be put in one folder inside `mods` and counts as one mod here (the loader also accepts a `romfslite` folder).

The one exception is `arc/data.trpfd`, the list of the files the game reads from its archive. A mod that ships loose files for archived resources (a translation, HD textures) carries its own copy of that list, and two such copies cannot both win. The port ignores every mod's own `arc/data.trpfd` (the log says so: `its own arc/data.trpfd is ignored`) and builds one at start: the game's list with the paths of the files of all enabled mods taken out, edited in place (the game does not accept a rewritten list), so each mod's files are seen. It is rebuilt only when the set of mod files changes; the result is `profile\mods\data.trpfd` with `data.trpfd.key` beside it. The log line `RomFS: arc/data.trpfd: ... removed from the game's list` says how many files it handled. Mods that do not touch archived resources never change the list.

## Far houses (optional, made on your PC)

Beyond 200 m the game shows a city block as one low-detail model. `tools/make_za_far_houses.py` raises that distance.
The launcher does it with one checkbox, off by default: Settings, Graphics, *Чёткие дальние дома / Sharp distant buildings*.
Switching it off there adds the mod to `mods_disabled`. The same tool can be run by hand.
It writes a mod, `mods\ZA-Far-Houses`, from your own RomFS; no game file is shipped with the port. It needs ooz in the
game folder (the setup downloads it with your consent). From the release folder, with the game closed:

```
python\python.exe -X utf8 tools\make_za_far_houses.py --game-dir <game folder>
```

`--distance` takes 200 to 1000 metres (default 400), `--dry-run` only lists what would change and `--restore` removes the mod.
Switch it off in the Mods tab like any other mod. It refuses to write when another enabled mod changes the same block
scenes or repacks `arc/data.trpfs`. The setup writes it too when run with `installer/prepare_za.py --far-houses`.
A larger distance uses more memory; its cost in speed has not been measured on all routes.

## Code patches (ExeFS)

Code patches (`.ips`, `.pchtxt`) are not applied by a game built with this release. The game's code is compiled ahead
of time, so a patch has to be built into `lumen.exe`, and the setup (`installer/prepare_za.py`,
[installer.md](installer.md)) does not do that. Going by the code (not tried), a mod with code patches stays off, its other files included, and the
log says why ("no build-cache/rebuild.txt").

## Renaming a mod folder

The port keys a mod by its folder name. A renamed folder counts as a new mod:

- it moves below the mods the list names, and comes back switched on.

Rename mod folders before you set them up in the menu, not after.

## What does not work

| On the Mods tab | Why | What to do |
|---|---|---|
| This folder has no romfs or exefs files. | The archive was unpacked one level too deep (`mods\Mod\Mod\romfs`), or it holds no game files. | Move the folders up so `romfs` sits directly in the mod's folder. |
| ... files are made for another game version and are left out. | The mod's files carry another update's version in their names (`.Product.<number>.`). | Download the mod's release for your game update. |
| Its code patches (exefs) are made for another game version. | The patch files name another update's build id. | Same: get the release for your update. |
| This mod brings its own game code (a subsdk plugin or a replaced main). | Mods that ship compiled Switch code cannot be loaded by the port. | No workaround; the whole mod stays off. |
| This mod patches the game code (exefs) in a way the port cannot apply. | The patch writes the game's data, not its code, or changes code in a form the port cannot build. | No workaround; the reason follows on the row. |
| The folder name contains \|. | The mod list uses `\|` between names. | Rename the folder. |

A mod never stops the game from starting. Whatever the port cannot use is left out and shown on the Mods tab.

## When something looks wrong

1. Switch the newest mod off on the Mods tab and restart. If the problem goes away, check that the mod is made for your
   game update and does not fight another mod over the same files.
2. `logs\totk.log` next to `lumen.exe` names every mod at the start (lines starting with `mods:`). Open log folder on the Advanced tab of
   the menu shows the logs.
3. When reporting a problem, attach `totk.log` and list your mods with the links you downloaded them from.
