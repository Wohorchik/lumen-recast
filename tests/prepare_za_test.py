#!/usr/bin/env python3
"""installer/prepare_za.py after a run that was stopped half way, and with a second one beside it. No game data: made-up
files, and a stand-in for the vendored extractor. Run: python tests/prepare_za_test.py"""
import io
import sys
import tempfile
import types
import unittest
from contextlib import redirect_stderr, redirect_stdout
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path[:0] = [str(ROOT / 'installer'), str(ROOT / 'updater'), str(ROOT / 'tools')]
import prepare_za  # noqa: E402
import za_check  # noqa: E402
import za_recon  # noqa: E402
from folder_lock import FolderLock  # noqa: E402

MAIN = b'NSO0' + bytes(0x3C) + za_check.BUILD_ID_PREFIX + bytes(0x100)
NPDM = b'META' + za_check.BASE_TITLE.to_bytes(8, 'little')
EXEFS = {'main': MAIN, 'main.npdm': NPDM, 'rtld': b'rtld', 'sdk': b'sdk' * 1000}


def fill(folder, files):
    folder.mkdir(parents=True, exist_ok=True)
    for name, data in files.items():
        (folder / name).write_bytes(data)
    return folder


def held(folder):
    return {p.name: p.read_bytes() for p in folder.iterdir()}


class Tests(unittest.TestCase):
    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.dir = Path(self._t.name).resolve()

    def tearDown(self):
        self._t.cleanup()

    def prepare(self, *args):
        out = io.StringIO()
        with redirect_stdout(out), redirect_stderr(out):
            code = prepare_za.main(['--root', str(self.dir / 'release'), *map(str, args)])
        err = self.dir / 'release' / 'logs' / 'prepare-error.txt'
        return code, err.read_text(encoding='utf-8') if err.is_file() else ''

    def test_exefs_left_by_a_stopped_copy_is_replaced(self):
        for move in (False, True):
            for left in (None, {'main': MAIN}, dict(EXEFS, sdk=b'sdk')):
                with self.subTest(move=move, left=left and sorted(left)), tempfile.TemporaryDirectory() as t:
                    t = Path(t)
                    src, game = fill(t / 'src', EXEFS), t / 'game' / 'exefs'
                    game.parent.mkdir()
                    if left:
                        fill(game, left)
                    fill(t / 'game' / 'exefs.partial', {'junk': b'x'})
                    expected = za_check.write_local_expected(src, t / 'expected.json')
                    prepare_za.put_exefs(src, game, expected, move)
                    self.assertEqual(held(game), EXEFS)
                    self.assertEqual(sorted(p.name for p in game.parent.iterdir()), ['exefs'])
                    prepare_za.put_exefs(t / 'not there', game, expected, move)   # already right: not touched

    def test_extraction_runs_again_after_a_stop(self):
        stop = [True]

        def main():
            out = Path(sys.argv[sys.argv.index('--output') + 1])
            self.assertFalse(out.exists())   # the vendored extractor refuses an existing folder
            fill(out, {'main': MAIN})
            if stop[0]:
                raise KeyboardInterrupt
            fill(out, EXEFS)
        sys.modules['extract_exefs'] = types.SimpleNamespace(main=main, program_nca=None)
        try:
            with redirect_stdout(io.StringIO()):
                with self.assertRaises(KeyboardInterrupt):
                    za_recon.extract_exefs('u.nsp', 'prod.keys', self.dir, 'update', True)
                stop[0] = False
                fill(self.dir / 'update' / 'exefs', {'rtld': b'old'})   # what an older release's stopped run left
                out = za_recon.extract_exefs('u.nsp', 'prod.keys', self.dir, 'update', True)
        finally:
            del sys.modules['extract_exefs']
        self.assertEqual(held(out), EXEFS)

    def test_exefs_of_the_file_picked_now_is_extracted(self):
        def main():
            fill(Path(sys.argv[sys.argv.index('--output') + 1]), EXEFS)
        sys.modules['extract_exefs'] = types.SimpleNamespace(main=main, program_nca=None)
        try:
            fill(self.dir / 'update' / 'exefs', {'main': MAIN, 'main.npdm': b'of another version'})
            with redirect_stdout(io.StringIO()):
                out = za_recon.extract_exefs('u.nsp', 'prod.keys', self.dir, 'update', True)
        finally:
            del sys.modules['extract_exefs']
        self.assertEqual(held(out), EXEFS)

    def test_second_setup_is_refused(self):
        exefs = fill(self.dir / 'exefs', EXEFS)
        with FolderLock(self.dir / 'release'):
            code, err = self.prepare('--exefs', exefs, '--check-only')
        self.assertEqual(code, prepare_za.PC_PROBLEM)
        self.assertIn('уже идёт установка', err)
        self.assertFalse((self.dir / 'release' / 'build').exists())
        self.assertEqual(self.prepare('--exefs', exefs, '--check-only')[0], prepare_za.OK)
        self.assertEqual(self.prepare('--exefs', exefs, '--check-only')[0], prepare_za.OK)   # the lock was given back

    def test_any_file_error_is_explained(self):
        exefs, real = fill(self.dir / 'exefs', EXEFS), prepare_za.put_exefs
        for code, text in ((28, 'Не хватило места'), (13, 'Закройте игру')):
            def broken(*a, **k):
                raise OSError(code, 'x')
            prepare_za.put_exefs, space = broken, prepare_za.SPACE_FULL
            prepare_za.SPACE_FULL = 0
            try:
                got, err = self.prepare('--exefs', exefs)
            finally:
                prepare_za.put_exefs, prepare_za.SPACE_FULL = real, space
            self.assertEqual(got, prepare_za.PC_PROBLEM)
            self.assertIn(text, err)

    def test_unpacked_files_of_a_failed_run_count(self):
        """A failed extraction leaves unpacked NSPs. The next run takes the whole ones again and needs that much less; the
        rest of what is left is deleted, not counted against the player."""
        files = fill(self.dir / 'picked', {'base.nsz': b'b', 'update.nsz': b'u', 'plain.nsp': b'p', 'prod.keys': b'k'})
        base, update, plain, keys = (files / n for n in ('base.nsz', 'update.nsz', 'plain.nsp', 'prod.keys'))
        out = self.dir / 'release' / 'build' / 'lumen-prepare'
        work, unit = out / 'prepare-work', 1000
        disk = [0]

        def usage(path):
            used = sum(p.stat().st_size for p in out.rglob('*') if p.is_file())
            return types.SimpleNamespace(free=disk[0] - used)

        def unpack(source, folder, tag):
            nsp = folder / f'{tag}.unpacked.nsp'
            nsp.write_bytes(bytes(5 * unit))
            return nsp

        def fails(*a, **k):
            raise SystemExit('decryption failed')
        ncz = types.SimpleNamespace(compressed=lambda f: ('nsz', []) if Path(f).suffix == '.nsz' else None,
                                    unpacked_size=lambda f: 5 * unit)
        run = ('--base', base, '--update', update, '--keys', keys)
        with mock.patch.dict(sys.modules, ncz=ncz), mock.patch.object(prepare_za, 'SPACE_FULL', 20 * unit), \
                mock.patch.object(prepare_za.shutil, 'disk_usage', usage), \
                mock.patch.object(za_recon, 'plain_container', unpack), mock.patch.object(za_recon, 'extract_exefs', fails):
            disk[0] = 21 * unit
            self.assertEqual(self.prepare(*run)[0], prepare_za.EXTRACT_FAILED)
            self.assertEqual(self.prepare(*run)[0], prepare_za.EXTRACT_FAILED)   # not "too little space"
            self.assertTrue((work / 'update.unpacked.nsp').is_file())
            # what cannot be used again is deleted: half files, an NSP of another file, the extractor's folders
            for half in (out / 'romfs.partial', out / 'romfs.work'):
                fill(half, {'x': bytes(4 * unit)})
            fill(work, {'base.unpacked.nsp': bytes(3 * unit), 'base.unpacked.nsp.part': bytes(4 * unit)})
            self.assertEqual(self.prepare(*run)[0], prepare_za.EXTRACT_FAILED)
            self.assertEqual([p.name for p in out.rglob('*') if p.is_file()], ['update.unpacked.nsp'])
            # really too little space is still said, with what is left to find
            disk[0] = 19 * unit
            code, err = self.prepare(*run)
            self.assertEqual(code, prepare_za.PC_PROBLEM)
            self.assertIn('Мало места', err)
            self.assertTrue((work / 'update.unpacked.nsp').is_file())
            # one picked as the game file is never deleted; an NSP that needs no unpacking has no use for the old one
            picked = unpack(None, work, 'base')
            self.assertEqual(prepare_za.left_unpacked({'base': picked, 'update': plain}, work, out / 'romfs'), [])
            self.assertEqual([p.name for p in work.iterdir() if p.is_file()], ['base.unpacked.nsp'])

    def test_dll_held_by_the_game_is_explained(self):
        exefs, romfs, gen = fill(self.dir / 'exefs', EXEFS), fill(self.dir / 'romfs', {}), fill(self.dir / 'gen', {})

        def busy(root, out):
            raise PermissionError(13, 'in use')
        plain, prepare_za.copy_bin_payload = prepare_za.copy_bin_payload, busy
        space, prepare_za.SPACE_REBUILD = prepare_za.SPACE_REBUILD, 0
        try:
            code, err = self.prepare('--exefs', exefs, '--romfs', romfs, '--gen', gen)
        finally:
            prepare_za.copy_bin_payload, prepare_za.SPACE_REBUILD = plain, space
        self.assertEqual(code, prepare_za.BUILD_FAILED)
        self.assertIn('Закройте игру', err)

    def test_no_warm_up_without_ooz(self):
        """runtime/boot.c starts the shader preparation when its script and list are there; without ooz it always fails,
        so both must be missing then, also after an earlier setup that copied them, and come back with ooz."""
        boot = (ROOT / 'runtime' / 'boot.c').read_text(encoding='utf-8')
        self.assertIn('!plat_file_exists(script) || !plat_file_exists(list)', boot)
        exefs, romfs, gen = fill(self.dir / 'exefs', EXEFS), fill(self.dir / 'romfs', {}), fill(self.dir / 'gen', {})
        fill(self.dir / 'release' / 'shader-prep', {name: b'x' for name, _ in prepare_za.SHADER_PAYLOAD})
        out = self.dir / 'release' / 'build' / 'lumen-prepare'
        script, listing, keys = (out / dst for _, dst in prepare_za.SHADER_PAYLOAD)
        fill(out / 'tools', {'prepare_shaders.py': b'of an earlier setup'})
        with mock.patch.multiple(prepare_za, copy_bin_payload=lambda *a: None, make_move_places=lambda *a: None,
                                 SPACE_REBUILD=0, subprocess=types.SimpleNamespace(
                                     run=lambda *a, **k: types.SimpleNamespace(returncode=0))):
            for ooz in (False, True, False):
                with self.subTest(ooz=ooz):
                    if ooz:
                        fill(out / 'ooz', {'ooz.pyd': b'x'})
                    else:
                        (out / 'ooz' / 'ooz.pyd').unlink(missing_ok=True)
                    code, err = self.prepare('--exefs', exefs, '--romfs', romfs, '--gen', gen, '--no-prompts')
                    self.assertEqual((code, err), (prepare_za.OK, ''))
                    self.assertEqual([p.is_file() for p in (script, listing, keys)], [ooz, ooz, True])

    def test_ready_marker_names_the_release(self):
        """The launcher compares it with its own VERSION to see a game built by an older release."""
        exefs, romfs, gen = fill(self.dir / 'exefs', EXEFS), fill(self.dir / 'romfs', {}), fill(self.dir / 'gen', {})
        fill(self.dir / 'release', {'VERSION': b'0.4.0+abc1234\n'})
        stubs = dict(copy_bin_payload=lambda *a: None, copy_shader_payload=lambda *a: None,
                     fetch_ooz=lambda *a: None, make_move_places=lambda *a: None, SPACE_REBUILD=0,
                     subprocess=types.SimpleNamespace(run=lambda *a, **k: types.SimpleNamespace(returncode=0)))
        plain = {name: getattr(prepare_za, name) for name in stubs}
        vars(prepare_za).update(stubs)
        try:
            code, err = self.prepare('--exefs', exefs, '--romfs', romfs, '--gen', gen, '--no-prompts')
        finally:
            vars(prepare_za).update(plain)
        self.assertEqual((code, err), (prepare_za.OK, ''))
        marker = self.dir / 'release' / 'build' / 'lumen-prepare' / prepare_za.READY_MARKER
        self.assertEqual(marker.read_text(encoding='utf-8'), '0.4.0+abc1234\n')


if __name__ == '__main__':
    unittest.main()
