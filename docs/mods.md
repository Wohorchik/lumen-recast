# Mods

Lumen Recast loads the mods players make for the Switch emulators (Ryujinx, yuzu and its forks): replacement game files in a `romfs` folder and code patches (`.ips`, `.pchtxt`). No mod ships with the port.

The mod loader (`runtime/mods.c`, `runtime/romfs.c`) is shared with the base project's first game. It looks for the title id of the game being run, `0100F43008C44000` for Pokémon Legends: Z-A. It has not been tested with a Z-A mod yet, and Z-A's data is packed differently from that game's (UI and other archives sit in `arc/data.trpfs`, see [controls.md](controls.md), PC button prompts), so which Z-A mods can work through replaced RomFS files is not verified. The passages below that came with the base project's game are marked.

## Install a mod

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
3. Start the game. A mod that patches the game's code makes the game rebuild itself first (see Code patches below).
4. Open the Mods tab to check the mod. Each row says how many game files the mod replaces and adds, and why a part of it is not used.

## Order and switches

The Mods tab lists every folder in `mods`. Select a mod and press A or Enter to switch it on or off. The top face button
or Ctrl+Up moves it up, the left face button or Ctrl+Down moves it down. When two mods change the same file, the
higher one wins; the lower mod's row says how many of its files the higher one covers. Changes apply after a restart.

The menu saves the order and the switches in `lumen.ini`, under `[mods]`, by folder name: `mods_order` and
`mods_disabled`. A folder the list does not name yet, such as a new or renamed one, goes below the named ones.

### Mods that change the same files

Two mods that edit the same game file do not combine: the higher one wins the whole file. A merged mod made by a tool of the emulator community can be put in one folder inside `mods` and counts as one mod here (the loader also accepts `romfslite`, the folder name TKMM, the base project's game's mod manager, uses).

The port merges the game's resource size table on its own when the RomFS has one (`System/Resource/ResourceSizeTable.*.rsizetable.zs`, `runtime/restbl.c`, `runtime/romfs.c` `restbl_overlay`): at every start with mods on, it combines the tables the mods ship and raises the entries for files a mod made larger or added. That table is a feature of the base project's first game; whether Z-A's RomFS has one is not verified, and when it has none this step does nothing. The log line `RomFS: resource size table: ...` appears only when it ran.

## Code patches (ExeFS)

A mod with `.ips` or `.pchtxt` files patches the game's code. A patch is for one game update: an `.ips` file is named
after the build id of the update's code (for Z-A 2.0.2, `B1F12FD919EAE86A`), a `.pchtxt` file names it on its `@nsobid` line. The game's code is compiled
ahead of time, so these patches are built into `lumen.exe`:

1. The first start after such a mod is added closes the game and opens the setup's rebuild window. The rebuild takes
   a few minutes (the shaders stay prepared), then the game starts again. Saves and settings are kept.
2. Until the rebuild succeeds, the whole mod stays off, its other files included.
3. After the rebuild the mod switches on and off from the Mods tab like any other, without another rebuild.

The rebuild needs the setup folder the game was installed from. When that folder was moved or deleted, run
the setup again on the same install folder. `mods_rebuild = off` under `[mods]` in
`lumen.ini` turns the automatic rebuild off. Not verified for Z-A: the headless setup that builds a Z-A install (`installer/prepare_za.py`, [installer.md](installer.md)) does not run `tools/exefs_patches.py` and does not write `build-cache\rebuild.txt`, which the game's rebuild step needs, so a mod with code patches probably stays off on a Z-A install ("no build-cache/rebuild.txt" in the log).

A code patch over one of the port's own patches (the 60 FPS patch and the other entries under
**Built into the port**) turns that built-in patch off while the mod is on. The mod's row names it.

A patch file may also change the game's data (constants and tables in its `.rodata` and `.data`). Those bytes are
stored into the loaded game at start, before it runs. When two mods write the same bytes, the higher one wins,
as with files.

## Renaming a mod folder

The port keys a mod by its folder name. A renamed folder counts as a new mod:

- it moves below the mods the list names, and comes back switched on;
- its code patches are built again, so the next start runs the rebuild.

Rename mod folders before you set them up in the menu, not after.

## HD texture packs

This section describes the base project's first game and does not apply to Pokémon Legends: Z-A as far as is known. Texture packs for that game's emulator builds grew a texture heap through a `System/HeapSize/Product.Nin_NX_NVN.HeapDef.byml.zs` file, which the port read at start (`runtime/resolution.c`), and `tex_heap_extra_mb` under `[mods]` in `lumen.ini` added room for packs without one. No Z-A texture pack has been tested, and Z-A's texture storage differs. For a pack that needs a lot of video memory on a GPU with less than 8 GB, `astc_bc = 1` under `[performance]` keeps ASTC textures at a quarter of the size (what it does for Z-A textures is not verified).

## What does not work

| On the Mods tab | Why | What to do |
|---|---|---|
| This folder has no romfs, exefs or cheats files. | The archive was unpacked one level too deep (`mods\Mod\Mod\romfs`), or it holds no game files. | Move the folders up so `romfs` sits directly in the mod's folder. |
| ... files are made for another game version and are left out. | The mod's files carry another update's version in their names (`.Product.<number>.`). | Download the mod's release for your game update. |
| Its code patches (exefs) are made for another game version. | The patch files name another update's build id. | Same: get the release for your update. |
| This mod brings its own game code (a subsdk plugin or a replaced main). | Mods that ship compiled Switch code cannot be loaded by the port. | No workaround; the whole mod stays off. |
| This mod patches the game code (exefs) in a way the port cannot apply. | The patch writes the game's data, not its code, or changes code in a form the port cannot build. | No workaround; the reason follows on the row. |
| The folder name contains \|. | The mod list uses `\|` between names. | Rename the folder. |

A mod never stops the game from starting. Whatever the port cannot use is left out and shown on the Mods tab.

## When something looks wrong

1. Switch the newest mod off on the Mods tab and restart. If the problem goes away, check that the mod is made for your
   game update and does not fight another mod over the same files.
2. `logs\totk.log` next to `lumen.exe` names every mod at the start (lines starting with `mods:`), and the resource size table (`RomFS: resource size table:`). Open log folder on the Advanced tab of
   the menu shows the logs.
3. When reporting a problem, attach `totk.log` and list your mods with the links you downloaded them from.
