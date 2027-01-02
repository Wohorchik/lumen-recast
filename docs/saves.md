# Save import and export

The launcher moves a Pokémon Legends: Z-A save into a slot, and out of it, without changing a byte of the game's
files. Nothing is re-encrypted and no user id is written into the save.

## What is accepted

A folder, a `.zip` or `.lumensave`, or a single `main` file. The launcher looks inside for the folder with a valid
`main`, so JKSV and Checkpoint backups, Ryujinx and yuzu or Eden save folders all work. In Ryujinx and Eden the
simplest source is the folder opened by "Open User Save Directory" or "Open Save Data Location". In a Ryujinx save
folder the committed copy `0` wins over the working copy `1`. Folder names are only hints; the file contents decide.

Select a slot, choose **Import from ZIP**, then **Replace: pick a ZIP**. The dialog initially shows `.zip` and `.lumensave`. Select **All files** to pick a file named exactly `main`. Cancel leaves the slot unchanged.

All files of the save folder are copied, not only `main`. A single picked `main` brings only itself and the game's
`backup` next to it; nothing else from its folder. Left out: `.nx_save_meta.bin` (JKSV), `.DS_Store`,
`desktop.ini`, `Thumbs.db`. Symbolic links and junctions inside a save are refused.

## How `main` is checked

1. The last 32 bytes are SHA-256(intro salt, the rest of the file, outro salt).
2. The rest is XOR-ed with a fixed 127 byte pad and is a list of blocks: a 32 bit key, then type, length and data
   masked by a xorshift32 stream seeded with the key.
3. Every block must parse, no key may repeat, and the walk must end exactly at the end of the file.
4. The blocks `0x0D66012C` (boxes), `0x3AA1A9AD` (party), `0x21C9BD44` (items), `0xE3E89BD1` (trainer),
   `0x19722C89` (box names) and `0x2D87BE5C` (Pokédex) must exist.

`0x0926555A` is the save revision (0 base, 1 Mega Dimension, 2 end of life). Sizes of `main` known from released
versions: `0x2F3284` (1.0.0), `0x2F3289` (1.0.2), `0x309FA6` (2.0.0), `0x309FB3` (2.0.1). Game 2.0.2 writes
`0x309FB3`, revision 2, 186 blocks (seen on saves made by this port). An unknown size or a missing revision is a
warning, not a refusal. Saves of 1.0.x and 2.0.0 have not been tested: we have no samples.

## LumenSave

A ZIP with `save/<files>` and `manifest.json`: `format` "LumenSave", `version` 2, `title_id`, `game_version`,
`save_revision`, `created`, `files`, and `entries` with path, size and SHA-256 of every file. Import refuses a
mismatch, a missing file or an unlisted one. Version 1 (without `entries`) is still read. There is no account id in
it. The hashes catch damage; they do not prove who made the file.

## Safety of an import

- The current save is copied to `saves/backup/<stamp>-import-<id>/<slot>/` and the copy is compared by SHA-256
  before anything changes.
- The new save is staged next to the old one and swapped in with two renames. `<profile>/save-import.journal` records
  each step, and the launcher finishes or rolls back an interrupted import when it opens the slot list or starts the
  game. Starting `totk.exe` by hand does not do this.
- The slot keeps its own `account.uid`; a slot without one gets it as part of the same journaled step.
- Earlier copies (before imports, and the game's own `save-backup`) can be restored from the slot page.

## The slot list

Slot names accept up to 40 Unicode code points. The first migration copies the original folder to `saves/backup/<stamp>-migrate` and keeps using the original.

`saves/slots.txt` names the slots. The `profile` folder, where the first game saves, becomes the slot "Основной"
("Main") automatically if there are no slots and the list is not damaged; if it cannot be copied, no other slot is made first. Deleting that slot only
takes it off the list, and a button under the list puts it back. If it was the only slot, the next start of the launcher
adds it again. The original folder stays in place. A missing list allows initial setup. An empty or damaged `slots.txt` is reported and
never written over.

## One game per profile

A running game holds `<profile>/lumen.lock` (`runtime/profile_lock.h`), and the launcher takes it for each import,
export, copy, removal and backup of a slot. A second game on the same profile shows a message and ends before it
touches anything; the launcher refuses the action. Games on different profiles do not see each other. The system
drops the lock when the process ends, also after a crash; the file stays, is empty and can be ignored. A profile on a
drive without file locks works without this check.

A first save that was cut off (power loss) is never loaded and never deleted: the game keeps it in
`<profile>/save-backup/unfinished-<time>`, and the slot page lists it as "недописанная" when it holds a `main`.

## Sources

The format facts above (sizes, block layout, keys, salts) come from the research published in
[PKHeX](https://github.com/kwsch/PKHeX) (Kaphotics and contributors, GPL-3.0) and
[pkBakery](https://github.com/Insektaure/pkBakery) (GPL-2.0); backup layouts from
[JKSV](https://github.com/J-D-K/JKSV) and Checkpoint. No code from these projects is included: the parser here is
written from the format description, checked against this repository's `tools/za_save.py` and real saves.
