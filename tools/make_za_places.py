#!/usr/bin/env python3
"""Make Pokemon Legends Z-A's move diamonds follow an Xbox or PlayStation pad's button places.

With pad_layout = xbox the Switch buttons play by label: A is the bottom button (Xbox A, PlayStation cross). The game
still draws each move where the Switch button is (A right, B bottom, X top, Y left), so the move shown on the right is
played by the bottom button. This writes copies of the player's own UI archives with the diamond's places exchanged
(top <-> left, right <-> bottom): A at the bottom, B on the right, X on the left, Y at the top.

The idea of renaming the battle diamond's panes is Hexveil404/PokeZ-ARecomp's (MIT, its "Xbox attack layout"); this is
written independently and covers the other diamonds too.

usage: make_za_places.py <romfs.bin> <index.json> <out> [--ooz FOLDER] [--mod ROMFS_ROOT ...] [--lang eng]
  --lang the archives of the game's language (Russian mods take eng). The archive without a language suffix holds
         Japanese text images and the game shows its images once it is a loose file, so it is written from this one.
  --mod  the RomFS root of an enabled mod, the mod that wins first. Where a mod has one of these archives (a
         translation does), the mod's file is edited instead of the game's, and mods.tsv records its SHA-256: the
         runtime serves the copy over that very file only. Run again after changing mods.
  <out>  the folder of romfs-index.bin; the overlay goes to <out>/romfs-places-xbox/ (loaded unless pad_layout =
         nintendo). Delete that folder to get the game's own places back.
The output holds game data: never commit or share it.
"""
import hashlib
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from za_trpfs import Trpfs, fnv64   # noqa: E402

FOLDER = 'romfs-places-xbox'
LANGS = ('', '_eng', '_fre', '_ger', '_ita', '_kor', '_ltm', '_sch', '_spa', '_tch', '_jpn', '_jpn_kanji')
PANES = (b'pan1', b'pic1', b'txt1', b'prt1', b'bnd1', b'wnd1', b'ali1', b'cpt1', b'scr1')
NAME, TRANSLATE = 12, 44      # offsets in a pane section: the name (24 bytes), the translation (3 floats)
TEXT_POSITION = 92            # offset in a txt1 section: the text's anchor (left, centre, right)


def sarc_members(data):
    """name -> (start, end) of every SARC member."""
    assert data[:4] == b'SARC' and data[6:8] == b'\xff\xfe', 'not a SARC archive'
    header, _, start = struct.unpack_from('<HxxII', data, 4)
    count = struct.unpack_from('<H', data, header + 6)[0]
    names = header + 12 + count * 16 + 8
    out = {}
    for i in range(count):
        _, attribute, lo, hi = struct.unpack_from('<4I', data, header + 12 + i * 16)
        at = names + (attribute & 0xffffff) * 4
        out[data[at:data.index(0, at)].decode()] = (start + lo, start + hi)
    return out


def panes(data, base):
    """name -> offset of every pane section of the BFLYT at data[base:]."""
    assert data[base:base + 4] == b'FLYT', 'not a BFLYT layout'
    pos = base + struct.unpack_from('<H', data, base + 6)[0]
    out = {}
    for _ in range(struct.unpack_from('<H', data, base + 16)[0]):
        magic, size = struct.unpack_from('<4sI', data, pos)
        if magic in PANES:
            out[bytes(data[pos + NAME:pos + NAME + 24]).split(b'\0')[0].decode()] = pos
        pos += size
    return out


def swap(data, a, b, offset, size):
    one, two = bytes(data[a + offset:a + offset + size]), bytes(data[b + offset:b + offset + size])
    data[a + offset:a + offset + size], data[b + offset:b + offset + size] = two, one


def check_diamond(data, at):
    """at: the offsets of four panes named top, right, left, bottom. Fail if the game's layout is another one."""
    (tx, ty), (rx, ry), (lx, ly), (bx, by) = [struct.unpack_from('<2f', data, p + TRANSLATE) for p in at]
    assert ty > max(ry, ly) and by < min(ry, ly) and rx > max(tx, bx) and lx < min(tx, bx), 'the panes are no diamond'


def rename_diamond(data, at, top, right, left, bottom):
    """The game finds these panes by name and each holds its own contents, so exchanging the names moves the moves and
    keeps every slot's look (the text on the right still runs to the right)."""
    found = [at[n] for n in (top, right, left, bottom)]
    check_diamond(data, found)
    swap(data, at[top], at[left], NAME, 24)
    swap(data, at[right], at[bottom], NAME, 24)


def move_slots(data, at):
    """btl_app_waza_last_0x: the four panes hold differently named children, so their places are exchanged instead of
    their names (slots are numbered clockwise from the top here). Each text's offset and anchor stay with the side."""
    check_diamond(data, [at[f'N_waza_pl_0{i}'] for i in (0, 1, 3, 2)])
    text_box = ('N_text_01', 'N_text_00', 'N_text_02', 'N_text_03')   # of slots 0..3, the game's own numbering
    for a, b in ((0, 3), (1, 2)):   # top <-> left, right <-> bottom
        swap(data, at[f'N_waza_pl_0{a}'], at[f'N_waza_pl_0{b}'], TRANSLATE, 12)
        swap(data, at[text_box[a]], at[text_box[b]], TRANSLATE, 12)
        for text in ('T_', 'T_sel_'):
            one, two = at.get(f'{text}0{a}'), at.get(f'{text}0{b}')
            if one is not None and two is not None:
                swap(data, one, two, TRANSLATE, 12)
                swap(data, one, two, TEXT_POSITION, 1)
    # The selection rings are siblings of the slots and sit on them: slot 0 has P_sel_ef_03, slots 1..3
    # P_sel_ef_00..02 (last_01; last_00 has only the first), so each takes its slot's new place.
    for slot, ring in enumerate(('P_sel_ef_03', 'P_sel_ef_00', 'P_sel_ef_01', 'P_sel_ef_02')):
        if ring in at:
            pane = at[f'N_waza_pl_0{slot}']
            data[at[ring] + TRANSLATE:at[ring] + TRANSLATE + 12] = data[pane + TRANSLATE:pane + TRANSLATE + 12]


def renamed(prefix):
    return lambda data, at: rename_diamond(data, at, *(f'{prefix}{i}' for i in range(4)))


# archive stem -> (folder, layout in it, edit). Each archive may exist once per language.
LAYOUTS = {
    'btl_app_waza_00': ('btl_app', 'blyt/btl_app_waza_00.bflyt', renamed('L_waza_0')),
    'btl_app_waza_last_00': ('btl_app', 'blyt/btl_app_waza_last_00.bflyt', move_slots),
    'btl_app_waza_last_01': ('btl_app', 'blyt/btl_app_waza_last_01.bflyt', move_slots),
    'status_top_00': ('status', 'blyt/status_top_00.bflyt', renamed('L_skill_list_0')),
    'waza_remember_00': ('waza_remember', 'blyt/waza_remember_00.bflyt', renamed('L_skill_0')),
    'box_top_00': ('box', 'blyt/box_top_00.bflyt', renamed('L_skill_0')),
    'bag_top_00': ('bag', 'blyt/bag_top_00.bflyt', renamed('L_skill_0')),
    'main_menu_top_00': ('main_menu', 'blyt/main_menu_top_00.bflyt', renamed('L_skill_0')),
}


def patch(data, layout, edit):
    data = bytearray(data)
    start, _ = sarc_members(data)[layout]
    edit(data, panes(data, start))
    return bytes(data)


def main(args):
    mods = []
    while '--mod' in args:
        at = args.index('--mod')
        if at + 1 >= len(args) or not (Path(args[at + 1]) / 'ui').is_dir():
            sys.exit('--mod needs the RomFS root of a mod with UI files (the folder holding ui/)')
        mods.append(Path(args[at + 1]))
        del args[at:at + 2]
    if '--ooz' in args:
        at = args.index('--ooz')
        if at + 1 >= len(args):
            sys.exit(__doc__)
        sys.path.insert(0, args[at + 1])
        del args[at:at + 2]
    lang = 'eng'
    if '--lang' in args:
        at = args.index('--lang')
        if at + 1 >= len(args) or '_' + args[at + 1] not in LANGS:
            sys.exit(__doc__)
        lang = args[at + 1]
        del args[at:at + 2]
    if len(args) != 3:
        sys.exit(__doc__)
    romfs_bin, index_json, out = args
    import ooz

    fs = Trpfs(romfs_bin, index_json)
    wanted = {fnv64(f'ui/data/{folder}/{stem}{lang}.arc'): (f'ui/data/{folder}/{stem}{lang}.arc', layout, edit)
              for stem, (folder, layout, edit) in LAYOUTS.items() for lang in LANGS}
    root = Path(out) / FOLDER
    done, lines, from_mods = set(), [], []

    def write(path, data, layout, edit):
        data = patch(data, layout, edit)
        target = root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        lines.append(f'{path}\t{len(data)}\t{hashlib.sha256(data).hexdigest()}\t-\n')

    # an archive can lie in another screen's pack (box_top in box_team_edit's), so every UI pack is looked through
    game = {}
    for i, pack in enumerate(fs.names):
        if not pack.startswith('arc/uidata'):
            continue
        for file_hash, kind, size, payload in fs.trpak(i):
            if file_hash in wanted and file_hash not in game:
                game[file_hash] = ooz.decompress(payload, size) if kind == 3 else payload
    for file_hash, data in game.items():
        path, layout, edit = wanted[file_hash]
        source = next((mod / path for mod in mods if (mod / path).is_file()), None)
        if source:
            data = source.read_bytes()
            from_mods.append(f'{path}\t{hashlib.sha256(data).hexdigest()}\n')
        else:
            data = game.get(fnv64(f'{path[:-len(".arc")]}_{lang}.arc'), data)   # only a base archive has one
        write(path, data, layout, edit)
        done.add(file_hash)
    missing = [stem for stem, (folder, _, _) in LAYOUTS.items()
               if not any(fnv64(f'ui/data/{folder}/{stem}{lang}.arc') in done for lang in LANGS)]
    if missing:
        sys.exit(f'not found in this RomFS: {", ".join(missing)}')
    (root / 'mods.tsv').write_text(''.join(sorted(from_mods)), newline='\n')
    # written last: a folder without a manifest is not loaded
    (root / 'manifest.tsv').write_text(''.join(sorted(lines)), newline='\n')
    print(f'{len(lines)} archives ({len(from_mods)} from mods) -> {root}')


if __name__ == '__main__':
    main(sys.argv[1:])
