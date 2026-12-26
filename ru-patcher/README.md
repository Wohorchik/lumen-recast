# Russian mod patcher (Lumen Recast Preview)

Builds a Russian language mod for Pokémon Legends: Z-A 2.0.2 from the player's own RomFS. No game file is shipped
here: every game file the mod changes is read from the player's RomFS and changed on the player's PC.

    python ru_patch.py --romfs <romfs.bin> --index <index.json> --ooz <ooz.pyd> --out <folder>

The output folder holds two mods, `ru-trpfd` and `RU-Z-A`. Start the game with `TOTK_MODS_DIR=<folder>`,
`TOTK_MODS_ORDER=ru-trpfd|RU-Z-A` and the game language set to Russian.

Needs Python 3, Pillow, fontTools, and ooz (Oodle decompressor, GPLv3) which the player fetches with `shader-prep/ooz_fetch.py`.

## What is in `data/`

| path | what | licence |
|---|---|---|
| `ru/dat_ru.json` | Russian text of 411 message files (63 152 lines), translated text; some names, codes and credits stay in Latin letters | project translation |
| `fonts-skel/*.bffnt` | eight font skeletons: container and tables, our Cyrillic glyphs and numero sign (the three composite-label fonts also a note and an arrow drawn in `tools/make_font_skeletons.py`), every other glyph blank | glyphs drawn from Roboto Condensed (Apache License 2.0) |
| `ru/*.bin` | the "Русский" and "Готово!" button pictures (BC7 and BC4 variants) | own drawing, Roboto Condensed (Apache-2.0) |
| `cyr/RobotoCondensed-*-cyr.ttf` | Cyrillic outlines (500 and 700 weight) merged at patch time into the player's own UniversNext menu fonts, which have no Cyrillic | Roboto Condensed (Apache License 2.0), text in `cyr/LICENSE-Roboto-Condensed.txt` |
| `expected.json`, `trpfd/hashes-full.txt` | hashes of the 2.0.2 build and the list of file hashes to release | facts |
| `pack145.json` | names and SHA-256 of 112 files (UI pictures and fonts) of a third-party pack | the pack is **not** shipped, its licence is unknown |

The fonts are finished on the player's PC (`ru_font.py`): the game's own Latin and digit glyphs are drawn into the
blank cells of the skeleton at their own size (no rescaling). The language screen and the menus use the game's
UniversNext fonts, which stop at Latin; `ru_otf.py` adds the Cyrillic letters (and a stress mark and an arrow) to the player's own copies of those two
files (without that the game draws Russian with a wide Japanese face and the letters look spaced out). Needs fontTools.
With `--pack` the pack's own fonts are used instead.

## Optional pack

The pack is Larich_D's translation (boosty.to/larichd, `switch_rus3.zip`): unzip it and point `--pack` at the folder
`0100F43008C44000` inside, the one that holds `romfs`.

`--pack <folder>` adds the translated pictures of the third-party pack ("Russian Machine Translation") when the
player has downloaded it themselves; every file is checked against `pack145.json`. Without it the menus' pictures
(bag, box, map and so on) stay English and everything else is Russian.

## From the release

The release folder carries this patcher next to `python\` (Pillow included). Run `ru-patcher\make-russian.bat <game folder>`
after the setup has built the game folder: it builds the two mods into `<game folder>\mods`. Then start the game and
pick Russian as the game language in the F1 menu (Game tab); the launcher only sets the language of the F1 menu itself.
The `.bat` is the only step; the setup does not run it yet.
