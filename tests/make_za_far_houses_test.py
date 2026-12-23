"""tools/make_za_far_houses.py on a synthetic RomFS: no game file, no ooz."""
import contextlib
import io
import json
import os
import struct
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools'))
import make_za_far_houses as m   # noqa: E402


class U64s(list):
    pass


def flat(root):
    """A FlatBuffer of {field: value}: bytes of a scalar are wrapped as (bytes,), str, bytes ([u8]), U64s, lists."""
    out = bytearray(4)

    def align():
        out.extend(bytes(-len(out) % 4))

    def emit(value):
        align()
        if isinstance(value, dict):
            slots = max(value) + 1
            sizes = {i: len(v[0]) if isinstance(v, tuple) else 4 for i, v in value.items()}
            vtable = len(out)
            offsets, used = [0] * slots, 4
            for i in sorted(value):
                offsets[i], used = used, used + sizes[i]
            out.extend(struct.pack(f'<{2 + slots}H', 4 + 2 * slots, used, *offsets))
            align()
            at = len(out)
            out.extend(struct.pack('<i', at - vtable) + bytes(used - 4))
            for i, v in value.items():
                if isinstance(v, tuple):
                    out[at + offsets[i]:at + offsets[i] + sizes[i]] = v[0]
                else:
                    link(at + offsets[i], v)
            return at
        at = len(out)
        if isinstance(value, U64s):
            out.extend(struct.pack(f'<I{len(value)}Q', len(value), *value))
        elif isinstance(value, list):
            out.extend(struct.pack('<I', len(value)) + bytes(4 * len(value)))
            for k, v in enumerate(value):
                link(at + 4 + 4 * k, v)
        else:
            raw = value.encode() if isinstance(value, str) else value
            out.extend(struct.pack('<I', len(raw)) + raw + (b'\0' if isinstance(value, str) else b''))
        return at

    def link(at, value):
        struct.pack_into('<I', out, at, emit(value) - at)

    link(0, root)
    return bytes(out)


def area(load, unload):
    """The nested component, 84 bytes: the table at 20, the two triples at +20 and +36 as in the game's."""
    table = struct.pack('<i3xB3f3f4x3f4x3f', 16, 2, -700, 0, -300, *[load] * 3, *[unload] * 3, 10, 20, 30)
    return struct.pack('<I7H2x', 20, 14, 64, 7, 8, 20, 36, 52) + table


def scene(load=200, unload=205, kind=m.AREA, areas=1):
    entry = {0: kind, 1: area(load, unload)}
    return flat({4: [{0: m.GROUP, 2: [entry] * areas}]})


def originals():
    return {p: scene(150, 250) if p == m.SPECIAL else scene() for p in m.PATHS}


def write_romfs(folder, scenes, kind=-1):
    """romfs.bin and index.json holding the scenes in two packs (the first path's pack is number 0)."""
    names = ['arc/a', 'arc/b']
    pack_of = {p: i % 2 for i, p in enumerate(scenes)}
    packs = []
    for n in range(2):
        inside = [p for p in scenes if pack_of[p] == n]
        packs.append(flat({0: U64s(m.fnv64(p) for p in inside),
                           1: [{1: (struct.pack('<b', kind),), 3: (struct.pack('<Q', len(scenes[p])),), 4: scenes[p]}
                               for p in inside]}))
    offsets = [16, 16 + len(packs[0])]
    index = flat({0: U64s(m.fnv64(n) for n in names), 1: U64s(offsets)})
    trpfs = b'ONEPACK\0' + struct.pack('<Q', offsets[1] + len(packs[1])) + packs[0] + packs[1] + index
    trpfd = flat({0: U64s(m.fnv64(p) for p in scenes), 1: names,
                  2: [{0: (struct.pack('<Q', pack_of[p]),)} for p in scenes],
                  3: [{0: (struct.pack('<Q', len(p)),)} for p in packs]})
    folder.mkdir(parents=True, exist_ok=True)
    (folder / 'romfs.bin').write_bytes(trpfs + trpfd)
    (folder / 'index.json').write_text(json.dumps({'files': [
        {'path': 'arc/data.trpfs', 'offset': 0, 'size': len(trpfs)},
        {'path': 'arc/data.trpfd', 'offset': len(trpfs), 'size': len(trpfd)}]}))


class Houses(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.game = Path(temp.name).resolve() / 'game'
        self.mod = self.game / 'mods' / m.MOD
        self.scenes = originals()
        write_romfs(self.game / 'romfs', self.scenes)
        for patch in (mock.patch.dict(os.environ, {}, clear=True),
                      mock.patch.object(m, 'SOURCE_SHA256', m.fingerprint(self.scenes))):
            patch.start()
            self.addCleanup(patch.stop)

    def tree(self):
        return {f.relative_to(self.game).as_posix(): f.read_bytes() for f in self.game.rglob('*') if f.is_file()}

    def values(self, path):
        data = (self.mod / 'romfs' / path).read_bytes()
        return [struct.unpack_from('<f', data, o[0])[0] for o in m.area_offsets(data)]

    def refused(self, pattern, **kw):
        before = self.tree()
        with self.assertRaisesRegex(m.Refused, pattern):
            m.sync(self.game, **kw)
        self.assertEqual(self.tree(), before)

    def put(self, name, data=b'foreign'):
        path = self.game / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def test_writes_every_scene_and_only_the_six_floats(self):
        self.assertIn('written', m.sync(self.game, distance=600))
        self.assertEqual(len(list(self.mod.rglob('*.trscn'))), 78)
        self.assertEqual(self.values(m.PATHS[0]), [600, 605])
        self.assertEqual(self.values(m.SPECIAL), [600, 700])
        old, new = self.scenes[m.PATHS[0]], (self.mod / 'romfs' / m.PATHS[0]).read_bytes()
        allowed = {o + k for triple in m.area_offsets(old) for o in triple for k in range(4)}
        self.assertEqual(len(old), len(new))
        self.assertLessEqual({i for i in range(len(old)) if old[i] != new[i]}, allowed)

    def test_repeat_then_another_distance(self):
        m.sync(self.game)
        times = {f: f.stat().st_mtime_ns for f in self.mod.rglob('*') if f.is_file()}
        self.assertIn('unchanged', m.sync(self.game))
        self.assertEqual(times, {f: f.stat().st_mtime_ns for f in times})
        self.assertIn('written', m.sync(self.game, distance=500))
        self.assertEqual(self.values(m.PATHS[0]), [500, 505])
        self.assertEqual(sorted(p.name for p in self.game.iterdir()), ['mods', 'romfs'])   # no work folder left

    def test_another_mod(self):
        foreign = self.put('mods/Other/romfs/' + m.PATHS[0])
        self.refused('same files: Other$')
        self.put('lumen.ini', b'mods_disabled = Other\n')
        m.sync(self.game)
        self.assertEqual(foreign.read_bytes(), b'foreign')

    def test_repacked_archive(self):
        self.put('mods/Big/romfs/arc/data.trpfs')
        self.refused('same files')

    def test_damaged_or_unknown_scenes(self):
        for name, data, pattern in (('number', scene(201), 'expected 200'), ('two', scene(areas=2), 'found 2'),
                                    ('kind', scene(kind='trinity_Other'), 'found 0'), ('cut', scene()[:40], None)):
            scenes = dict(originals(), **{m.PATHS[3]: data})
            write_romfs(self.game / 'romfs', scenes)
            with self.subTest(name):
                self.refused('not the block scenes')   # the fingerprint stops them first
                with mock.patch.object(m, 'SOURCE_SHA256', m.fingerprint(scenes)), contextlib.redirect_stderr(io.StringIO()):
                    self.assertEqual(m.main(['--game-dir', str(self.game)]), 1)
                    self.assertFalse(self.mod.exists())
                    if pattern:
                        self.refused(pattern)

    def test_compression(self):
        write_romfs(self.game / 'romfs', self.scenes, kind=3)
        with mock.patch.dict(sys.modules, {'ooz': types.SimpleNamespace(decompress=lambda data, size: data[:size])}):
            self.assertIn('written', m.sync(self.game))
        write_romfs(self.game / 'romfs', self.scenes, kind=2)
        self.refused('unknown compression')

    def test_dry_run(self):
        before = self.tree()
        with contextlib.redirect_stdout(io.StringIO()) as out:
            self.assertIn('would write', m.sync(self.game, dry_run=True))
        self.assertIn('150/250 -> 400/500', out.getvalue())
        self.assertEqual(self.tree(), before)
        self.assertFalse(self.mod.parent.exists())

    def test_restore(self):
        self.assertIn('nothing to remove', m.sync(self.game, restore=True))
        m.sync(self.game)
        self.assertIn('would remove', m.sync(self.game, restore=True, dry_run=True))
        self.assertTrue(self.mod.is_dir())
        (self.game / 'romfs' / 'romfs.bin').unlink()   # removing needs no game file
        self.assertIn('removed', m.sync(self.game, restore=True))
        self.assertFalse(self.mod.exists())

    def test_a_changed_or_foreign_folder_is_left_alone(self):
        foreign = self.put(f'mods/{m.MOD}/notes.txt')
        self.refused('not written by this tool')
        self.refused('not written by this tool', restore=True)
        foreign.unlink()
        self.mod.rmdir()
        m.sync(self.game)
        extra = self.put(f'mods/{m.MOD}/notes.txt')
        self.refused('added or removed', restore=True)
        extra.unlink()
        self.put(f'mods/{m.MOD}/romfs/{m.PATHS[0]}', b'edited')
        self.refused('edited by hand', restore=True)
        self.refused('edited by hand', distance=600)

    def test_failed_swap_keeps_the_old_mod(self):
        m.sync(self.game)
        before, rename = self.tree(), os.rename

        def fail(source, target):
            if Path(source).name == 'new':
                raise PermissionError('synthetic')
            rename(source, target)

        with mock.patch.object(m.os, 'rename', fail), self.assertRaises(PermissionError):
            m.sync(self.game, distance=600)
        self.assertEqual(self.tree(), before)

    def test_the_pinned_scenes_are_checked(self):
        with mock.patch.object(m, 'SOURCE_SHA256', '0' * 64):
            self.refused('not the block scenes')

    def test_a_console_that_cannot_show_the_path(self):
        game = self.game.with_name('дом')
        self.game.rename(game)
        console = io.TextIOWrapper(io.BytesIO(), encoding='cp1252')
        with contextlib.redirect_stdout(console):
            self.assertEqual(m.main(['--game-dir', str(game)]), 0)

    def test_distance_limits(self):
        self.assertEqual((m.distance_value('200'), m.distance_value(1000)), (200, 1000))
        for value in (199, 1001, 600.5, '600.5', 'nan'):
            with self.assertRaises(m.argparse.ArgumentTypeError):
                m.distance_value(value)


if __name__ == '__main__':
    unittest.main()
