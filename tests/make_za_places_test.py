"""tools/make_za_places.py on synthetic data: the diamond's exchange, the settings, the mods' order, the stamp."""
import os
import struct
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools'))
import make_za_places as m  # noqa: E402


def pane(name, x, y):
    body = bytearray(84 - 8)
    body[4:4 + len(name)] = name.encode()
    struct.pack_into('<3f', body, m.TRANSLATE - 8, x, y, 0.0)
    return b'pan1' + struct.pack('<I', 8 + len(body)) + bytes(body)


def layout(places):
    sections = b''.join(pane(n, x, y) for n, (x, y) in places.items())
    head = struct.pack('<4sHHIIHH', b'FLYT', 0xFEFF, 20, 0, 20 + len(sections), len(places), 0)
    return bytearray(head + sections)


class Diamond(unittest.TestCase):
    def test_names_are_exchanged(self):
        data = layout({'S0': (0, 10), 'S1': (10, 0), 'S2': (-10, 0), 'S3': (0, -10)})
        before = m.panes(data, 0)
        m.rename_diamond(data, before, 'S0', 'S1', 'S2', 'S3')
        after = m.panes(data, 0)
        self.assertEqual(after['S0'], before['S2'])   # the first slot's contents now sit on the left
        self.assertEqual(after['S1'], before['S3'])   # the right one at the bottom

    def test_another_layout_is_refused(self):
        data = layout({'S0': (0, 0), 'S1': (10, 0), 'S2': (20, 0), 'S3': (30, 0)})
        with self.assertRaises(AssertionError):
            m.rename_diamond(data, m.panes(data, 0), 'S0', 'S1', 'S2', 'S3')


class Language(unittest.TestCase):
    def test_the_runtimes_choice(self):
        for values, suffix in (({'lang': 'fr-CA'}, 'fre'), ({'lang': 'ru'}, 'eng'), ({'lang': 'zh-TW'}, 'tch'),
                               ({'locale': 'es-MX'}, 'ltm'), ({'locale': 'es-ES'}, 'spa'), ({'locale': 'zh-HK'}, 'tch'),
                               ({'locale': 'zh-SG'}, 'sch'), ({'locale': 'de_DE'}, 'ger'), ({'locale': 'pl-PL'}, 'eng')):
            self.assertEqual(m.language(values), suffix, values)


class Generate(unittest.TestCase):
    def test_a_mods_broken_archive_costs_that_screen_only(self):
        files = [(m.fnv64(f'ui/data/{folder}/{stem}_eng.arc'), 0, 4, b'game')
                 for stem, (folder, _, _) in m.LAYOUTS.items()]

        class Fs:
            names = ['arc/uidata_all']

            def __init__(self, *a):
                pass

            def trpak(self, i):
                return files

        def edit(data, layout, _):
            if data == b'bad':
                raise AssertionError('not a SARC archive')
            return data

        with tempfile.TemporaryDirectory() as tmp:
            bad = Path(tmp) / 'mod' / 'ui' / 'data' / 'box' / 'box_top_00_eng.arc'
            bad.parent.mkdir(parents=True)
            bad.write_bytes(b'bad')
            with mock.patch.object(m, 'Trpfs', Fs), mock.patch.object(m, 'patch', edit), \
                    mock.patch.dict(sys.modules, {'ooz': mock.Mock()}):
                m.generate('r', 'i', tmp, [Path(tmp) / 'mod'], 'eng')
            manifest = (Path(tmp) / m.FOLDER / 'manifest.tsv').read_text()
            self.assertEqual(len(manifest.splitlines()), len(m.LAYOUTS) - 1)
            self.assertNotIn('box_top_00', manifest)
            self.assertIn('box_top_00', (Path(tmp) / m.FOLDER / 'skipped.txt').read_text())
            self.assertEqual((Path(tmp) / m.FOLDER / 'mods.tsv').read_text(), '')


class Sync(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.game = Path(tmp.name).resolve()
        for rel in ('romfs/romfs.bin', 'romfs/index.json', 'romfs-index.bin', 'ooz/ooz.pyd'):
            self.put(rel, b'x')
        self.calls = []
        env = {k: v for k, v in os.environ.items() if not k.startswith('TOTK_')}
        patch = mock.patch.dict(os.environ, env, clear=True)
        patch.start()
        self.addCleanup(patch.stop)

    def put(self, rel, data):
        path = self.game / rel
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def fake(self, romfs_bin, index_json, out, mods, lang):
        self.calls.append((mods, lang))
        self.put(f'{m.FOLDER}/manifest.tsv', b'')

    def sync(self):
        with mock.patch.object(m, 'generate', self.fake):
            return m.sync(self.game)

    def test_written_once_and_again_when_a_mod_or_the_language_changes(self):
        arc = 'ui/data/box/box_top_00_eng.arc'
        self.put(f'mods/b/romfs/{arc}', b'b')
        self.put(f'mods/a/atmosphere/contents/{m.TITLE}/romfs/{arc}', b'a')
        self.put('mods/off/romfs/x', b'')
        self.put('mods/code/romfs/x', b'')
        self.put('mods/code/exefs/subsdk9', b'')
        self.put('lumen.ini', b'[mods]\nmods_order = b\nmods_disabled = off\n[language]\nlang = ru\n')
        self.assertEqual(self.sync(), 'move places written')
        mods, lang = self.calls[-1]
        self.assertEqual([p.relative_to(self.game).parts[1] for p in mods], ['b', 'a'])
        self.assertEqual(lang, 'eng')
        self.assertEqual(self.sync(), 'move places up to date\n')
        self.put(f'mods/b/romfs/{arc}', b'changed')
        self.assertEqual(self.sync(), 'move places written')
        self.put('lumen.ini', b'lang = fr-CA\n')
        self.assertEqual(self.sync(), 'move places written')
        self.assertEqual(self.calls[-1][1], 'fre')
        self.assertEqual(len(self.calls), 3)

    def test_no_ooz_writes_nothing(self):
        (self.game / 'ooz' / 'ooz.pyd').unlink()
        self.assertIn('no ooz', self.sync())
        self.assertEqual(self.calls, [])


if __name__ == '__main__':
    unittest.main()
