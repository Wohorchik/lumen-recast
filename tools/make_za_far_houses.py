#!/usr/bin/env python3
"""Make Pokemon Legends Z-A keep detailed buildings farther away, as a local mod built from the player's own RomFS.

Beyond 200 m the game replaces a city block with one merged low-detail model. The distance is stored in the
trinity_ConditionalStreamingArea component of each block's scene (.trscn): two float triples, the half extents at
which the detailed block loads and unloads. This writes copies of the 78 block scenes of 2.0.2 with larger numbers
to <mods>/ZA-Far-Houses/.

usage: make_za_far_houses.py --game-dir <game folder> [--distance METRES] [--dry-run]
       make_za_far_houses.py --game-dir <game folder> --restore [--dry-run]
  --game-dir  the folder of lumen.exe: the RomFS, ooz and the mods folder come from its lumen.ini.
  --distance  200 to 1000, default DISTANCE below. The unload distance keeps its margin over the load distance.
  --restore   removes the mod, only if every file in it is still the one this tool wrote.
To switch the mod off without removing it, add ZA-Far-Houses to mods_disabled in lumen.ini (the F1 menu does that).
Nothing is written if a scene, a number or another enabled mod is not what is expected. Run with the game closed.
The output holds game data: never commit or share it.
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from make_za_places import mod_roots, settings   # noqa: E402
from za_trpfs import FB, Trpfs, fnv64   # noqa: E402

MOD = 'ZA-Far-Houses'
DISTANCE = 400   # metres: the one default, for the command line, the setup and the launcher
STAMP = 'far-houses.json'
OWNER = 'lumen-recast/make_za_far_houses'
GROUP = 'trinity_ConditionalStreamingGroup'
AREA = 'trinity_ConditionalStreamingArea'
# SHA-256 of the concatenated SHA-256 of the 78 original 2.0.2 scenes, in PATHS order
SOURCE_SHA256 = 'a00ef2e4301c8c9a6f3aedd4945abb84486b34d4b6f4185b1c333f9f6dc444d6'


def _paths():
    stems = [f't1_bk{i:02}' for i in range(1, 26)]
    stems += ['t1_bk03_replace01', 't1_bk03_replace02', 't1_bk08_replace01', 't1_bk13_replace01',
              't1_bk14_replace01', 't1_bk14_replace02']
    for group, numbers in (('lb', (1, 2, 3, 4, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 22, 23, 24)),
                           ('nb1', (3, 4, 5, 8, 9, 10, 14, 15)),
                           ('nb2', (6, 7, 11, 12, 16, 17, 18, 21, 22)),
                           ('nb3', (17, 18, 19, 21, 22, 23, 24, 25))):
        stems += [f't1_{group}_bk{i:02}' for i in numbers]
    return tuple(f'world/ik_scene/field/area/t1/sub_scene/{s}_/{s}_0.trscn' for s in stems)


PATHS = _paths()
SPECIAL = next(p for p in PATHS if p.endswith('/t1_bk13_replace01_0.trscn'))   # the one with other numbers


class Refused(Exception):
    pass


def require(ok, message):
    if not ok:
        raise Refused(message)


def original_distances(path):
    """(load, unload) half extent of the game's own scene."""
    return (150.0, 250.0) if path == SPECIAL else (200.0, 205.0)


def area_offsets(data):
    """The offsets in a scene of the six floats of its one streaming area: (load x y z), (unload x y z).
    A scene entry is {0 type, 1 data: a nested FlatBuffer, 2 children}; the root's field 4 lists the top entries."""
    fb, found = FB(data), []

    def walk(vector, parent, depth):
        require(depth < 24, 'scene nested too deep')
        start, count = fb.vec(vector)
        for k in range(count):
            entry = start + 4 * k + fb.u32(start + 4 * k)
            name, count_ = fb.vec(fb.field(entry, 0))
            kind = bytes(data[name:name + count_]).decode('latin1')
            if kind == AREA:
                require(parent == GROUP, 'streaming area outside its group')
                found.append(fb.vec(fb.field(entry, 1)))
            if fb.field(entry, 2):
                walk(fb.field(entry, 2), kind, depth + 1)

    walk(fb.field(fb.root(), 4), None, 0)
    require(len(found) == 1, f'expected one streaming area, found {len(found)}')
    start, size = found[0]
    require(size == 84 and start + size <= len(data), f'unknown streaming area of {size} bytes')
    area = FB(data[start:start + size])
    table = area.root()
    fields = [area.field(table, i) for i in (2, 3)]
    require(all(fields) and [f - table for f in fields] == [20, 36], 'unknown streaming area layout')
    return tuple(tuple(start + f + 4 * i for i in range(3)) for f in fields)


def patch_scene(path, data, distance):
    """A copy of the scene with the block's detail distance set; only the six floats change."""
    out = bytearray(data)
    load, unload = original_distances(path)
    for offsets, old, new in zip(area_offsets(data), (load, unload), (distance, distance + unload - load)):
        for at in offsets:
            found = struct.unpack_from('<f', data, at)[0]
            require(found == old, f'{path}: expected {old} at {at}, found {found}')
            struct.pack_into('<f', out, at, new)
    return bytes(out)


def digest(data):
    return hashlib.sha256(data).hexdigest()


def fingerprint(scenes):
    return digest(b''.join(hashlib.sha256(scenes[p]).digest() for p in PATHS))


def read_scenes(game_dir, romfs):
    """path -> the game's own bytes of every block scene."""
    fs = Trpfs(romfs / 'romfs.bin', romfs / 'index.json')
    try:
        wanted = {fnv64(p): p for p in PATHS}
        packs = fs.packs_of(wanted)
        require(len(packs) == len(PATHS), f'{len(PATHS) - len(packs)} block scenes are not in this RomFS')
        out = {}
        for pack in sorted(set(packs.values())):
            for file_hash, kind, size, payload in fs.trpak(pack):
                if file_hash not in wanted:
                    continue
                require(kind in (-1, 3), f'unknown compression {kind}: {wanted[file_hash]}')
                if kind == 3:
                    if str(game_dir / 'ooz') not in sys.path:
                        sys.path.insert(0, str(game_dir / 'ooz'))
                    import ooz
                    out[wanted[file_hash]] = bytes(ooz.decompress(bytes(payload), size))
                else:
                    out[wanted[file_hash]] = bytes(payload)
        require(len(out) == len(PATHS), f'{len(PATHS) - len(out)} block scenes are missing from their packs')
        return out
    finally:
        fs.f.close()


def check_mods(game_dir, values, root):
    """Refuse when another enabled mod has one of the scenes, or repacks the archive they sit in."""
    folder = Path(values.get('mods_dir') or game_dir / 'mods')   # as mod_roots finds the mods
    folder = folder if folder.is_absolute() else game_dir / folder
    taken = []
    for other in mod_roots(game_dir, values):
        if other.parent.name == MOD or root in other.parents:
            continue
        if any((other / p).is_file() for p in ('arc/data.trpfs', *PATHS)):
            taken.append(other.relative_to(folder).parts[0])
    # names, not paths: the launcher shows this line in a small space
    require(not taken, 'switch these mods off first, they change the same files: ' + ', '.join(taken))


def read_owned(root):
    """The stamp of a mod folder this tool wrote and nobody changed since; refused otherwise."""
    require(root.is_dir() and not root.is_symlink() and (root / STAMP).is_file(),
            f'{root} exists and was not written by this tool')
    stamp = json.loads((root / STAMP).read_text(encoding='utf-8'))
    require(isinstance(stamp, dict) and stamp.get('owner') == OWNER, f'{root}: the stamp is not of this tool')
    present = {f.relative_to(root).as_posix() for f in root.rglob('*') if f.is_symlink() or not f.is_dir()}
    require(present == {STAMP} | {'romfs/' + p for p in PATHS}, f'{root}: files were added or removed')
    for path in PATHS:
        require(digest((root / 'romfs' / path).read_bytes()) == stamp['files'][path], f'edited by hand: {root / "romfs" / path}')
    return stamp


def work_folder(root):
    """A scratch folder beside the mods folder, not in it: the runtime would load a half written folder as a mod."""
    return Path(tempfile.mkdtemp(prefix='.far-houses-', dir=root.parent.parent))


def remove(root):
    """Moves the mod out of the mods folder in one step (a file held open stops it whole), then deletes it."""
    work = work_folder(root)
    try:
        os.rename(root, work / 'old')
    finally:
        shutil.rmtree(work, ignore_errors=True)


def install(root, files, stamp):
    """Puts the new folder in place of the old one; the old one comes back if that fails."""
    root.parent.mkdir(parents=True, exist_ok=True)
    work = work_folder(root)
    old = work / 'old'
    try:
        for path, data in files.items():
            target = work / 'new' / 'romfs' / path
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(data)
        (work / 'new' / STAMP).write_text(json.dumps(stamp, indent=1) + '\n', encoding='utf-8')
        if root.exists():
            os.rename(root, old)
        try:
            os.rename(work / 'new', root)
        except OSError:
            if old.exists():
                os.rename(old, root)
            raise
    finally:
        if old.exists() and not root.exists():
            print(f'far houses: the previous mod is kept in {old}', file=sys.stderr)
        else:
            shutil.rmtree(work, ignore_errors=True)


def distance_value(value):
    try:
        number = int(str(value))
    except ValueError:
        number = 0
    if not 200 <= number <= 1000:
        raise argparse.ArgumentTypeError('the distance is a whole number of metres from 200 to 1000')
    return number


def sync(game_dir, romfs=None, distance=DISTANCE, dry_run=False, restore=False):
    """Makes, renews or removes the mod of a game folder. Returns a line saying what happened; raises on a refusal."""
    game_dir = Path(game_dir).resolve()
    values = settings(game_dir)

    def place(key, default):
        path = Path(values.get(key) or default)
        return path if path.is_absolute() else game_dir / path

    root = place('mods_dir', 'mods').resolve() / MOD
    previous = read_owned(root) if os.path.lexists(root) else None
    if restore:
        if previous is None:
            return f'far houses: nothing to remove, no {root}'
        if not dry_run:
            remove(root)
        return f'far houses: {"would remove" if dry_run else "removed"} {root}'

    distance = distance_value(distance)
    check_mods(game_dir, values, root)
    originals = read_scenes(game_dir, Path(romfs).resolve() if romfs else place('romfs', 'romfs'))
    found = fingerprint(originals)
    require(found == SOURCE_SHA256, f'these are not the block scenes of 2.0.2 (SHA-256 {found})')
    files = {p: patch_scene(p, originals[p], distance) for p in PATHS}
    stamp = {'owner': OWNER, 'distance': distance, 'files': {p: digest(d) for p, d in files.items()}}
    state = f'{distance} m, {len(files)} scenes in {root}'
    if MOD in (values.get('mods_disabled') or '').split('|'):
        state += ' (switched off by mods_disabled)'
    if previous == stamp:
        return f'far houses: unchanged: {state}'
    if dry_run:
        for path in PATHS:
            load, unload = original_distances(path)
            print(f'{path}: {load:g}/{unload:g} -> {distance:g}/{distance + unload - load:g}')
        return f'far houses: would write {state}'
    install(root, files, stamp)
    return f'far houses: written: {state}'


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--game-dir', type=Path, required=True)
    what = ap.add_mutually_exclusive_group()
    what.add_argument('--distance', type=distance_value, default=DISTANCE)
    what.add_argument('--restore', action='store_true')
    ap.add_argument('--dry-run', action='store_true')
    a = ap.parse_args(argv)
    if hasattr(sys.stdout, 'reconfigure'):   # a console that cannot show the folder's name must not fail a finished run
        sys.stdout.reconfigure(errors='backslashreplace')
    try:
        print(sync(a.game_dir, distance=a.distance, dry_run=a.dry_run, restore=a.restore))
    except Exception as e:   # a damaged file fails in many ways (struct.error, TypeError, ...): all are a refusal
        print(f'far houses: nothing was changed: {type(e).__name__}: {e}', file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
