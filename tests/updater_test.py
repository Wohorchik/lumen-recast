#!/usr/bin/env python3
"""Synthetic tests of updater/lumen_updater.py: no network, keys made on the fly."""
import base64
import errno
import io
import json
import os
import subprocess
import sys
import tempfile
import threading
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'updater'))
sys.path.insert(0, str(ROOT / 'tools'))
import lumen_updater as lu  # noqa: E402
import make_update_manifest as mk  # noqa: E402
from cryptography.hazmat.primitives import serialization  # noqa: E402
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey  # noqa: E402

URL = lu.ARCHIVE_PREFIX + 'v1/R.zip'
MURL = 'https://example.invalid/update-manifest.json'


def make_zip(path, files):
    with zipfile.ZipFile(path, 'w') as z:
        for n, d in files.items():
            z.writestr('LumenRecast/' + n, d)


class World:
    """A release folder, a signing key and a fake network."""
    def __init__(self, tmp):
        # resolved as Updater resolves its root: the temporary folder can be a short (8.3) name or a link, and the
        # locked-file tests compare paths as text
        self.tmp = Path(tmp).resolve()
        self.key = Ed25519PrivateKey.generate()
        self.pub = self.key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        self.root = self.tmp / 'root'
        self.root.mkdir()
        self.net = {}

    def publish(self, version, files, **extra):
        z = self.tmp / f'r{version}.zip'
        make_zip(z, files)
        m = mk.build(z, URL, version, **extra)
        data, sig = mk.sign(m, self.key)
        self.net[MURL] = data
        self.net[MURL + '.sig'] = sig.encode()
        self.net[URL] = z.read_bytes()

    def fetch(self, url, dest=None, limit=0):
        data = self.net[url]
        if dest is None:
            return data
        Path(dest).write_bytes(data)
        return lu.hashlib.sha256(data).hexdigest()

    def updater(self, key=None):
        return lu.Updater(self.root, pubkey=key or self.pub, fetch=self.fetch, manifest_url=MURL)


class Tests(unittest.TestCase):
    def setUp(self):
        self._t = tempfile.TemporaryDirectory()
        self.w = World(self._t.name)
        (self.w.root / 'VERSION').write_text('0.1.0')
        for n, d in {'LumenRecast.exe': 'old-exe', 'tools/a.py': 'old-a', 'gone.txt': 'x'}.items():
            p = self.w.root / n
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(d)
        # player data
        for n in ('profile/save/slot0.sav', 'mods/m1/file', 'build/lumen-prepare/lumen.exe', 'lumen.ini', 'logs/totk.log'):
            p = self.w.root / n
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text('mine')
        self.w.publish('0.2.0', {'LumenRecast.exe': 'new-exe', 'tools/a.py': 'new-a', 'VERSION': '0.2.0', 'new.txt': 'n'})

    def tearDown(self):
        self._t.cleanup()

    def data_intact(self):
        for n in ('profile/save/slot0.sav', 'mods/m1/file', 'build/lumen-prepare/lumen.exe', 'lumen.ini', 'logs/totk.log'):
            self.assertEqual((self.w.root / n).read_text(), 'mine', n)

    def test_disk_full_is_named(self):
        self.assertEqual(lu.error_text(OSError(errno.ENOSPC, 'x')), lu.NO_SPACE)
        self.assertIn('denied', lu.error_text(OSError(errno.EACCES, 'denied')))

    def test_check_and_apply(self):
        u = self.w.updater()
        self.assertTrue(u.check()['update_available'])
        r = u.apply()
        self.assertEqual(r['status'], 'updated')
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'new-exe')
        self.assertTrue((self.w.root / 'new.txt').is_file())
        self.assertEqual(u.current_version(), '0.2.0')
        self.data_intact()
        self.assertFalse(u.check()['update_available'])
        self.assertEqual(u.apply()['status'], 'up-to-date')

    def test_rollback(self):
        u = self.w.updater()
        u.apply()
        u.rollback()
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertFalse((self.w.root / 'new.txt').exists())
        self.assertEqual(u.current_version(), '0.1.0')
        self.data_intact()

    def test_removed_files_and_second_update(self):
        u = self.w.updater()
        u.apply()
        self.w.publish('0.3.0', {'LumenRecast.exe': 'v3', 'VERSION': '0.3.0'})
        r = u.apply()
        self.assertGreaterEqual(r['removed'], 2)   # tools/a.py, new.txt (listed by the 0.2.0 manifest)
        self.assertFalse((self.w.root / 'tools/a.py').exists())
        self.assertTrue((self.w.root / 'gone.txt').exists())   # never installed by a manifest: left alone
        u.rollback()
        self.assertEqual((self.w.root / 'tools/a.py').read_text(), 'new-a')
        self.assertEqual(u.current_version(), '0.2.0')
        self.data_intact()

    def test_bad_signature(self):
        self.w.net[MURL + '.sig'] = base64.b64encode(b'x' * 64)
        with self.assertRaises(lu.UpdateError):
            self.w.updater().check()
        other = Ed25519PrivateKey.generate().public_key().public_bytes(
            serialization.Encoding.Raw, serialization.PublicFormat.Raw)
        self.w.publish('0.2.0', {'a': 'b'})
        with self.assertRaises(lu.UpdateError):
            self.w.updater(key=other).check()

    def test_tampered_manifest(self):
        self.w.net[MURL] = self.w.net[MURL].replace(b'0.2.0', b'9.9.9')
        with self.assertRaises(lu.UpdateError):
            self.w.updater().check()

    def test_tampered_archive_leaves_files(self):
        z = bytearray(self.w.net[URL])
        z[40] ^= 1
        self.w.net[URL] = bytes(z)
        with self.assertRaises(Exception):
            self.w.updater().apply()
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')

    def test_protected_paths_refused(self):
        for bad in ('profile/x.sav', 'lumen.ini', 'mods/a', 'build/lumen-prepare/lumen.exe', 'x/slot.SAV',
                    'Profile/a', '../evil', '/abs', 'a/../b', 'c:evil', 'back\\slash'):
            with self.assertRaises(lu.UpdateError, msg=bad):
                lu.check_rel(bad)
        z = self.w.tmp / 'bad.zip'
        make_zip(z, {'mods/evil.dll': 'x'})
        with self.assertRaises(lu.UpdateError):
            mk.build(z, URL, '9.0.0')

    def test_failure_midway_restores(self):
        u = self.w.updater()
        orig = lu.os.replace
        calls = []

        def flaky(a, b):
            calls.append(b)
            if len(calls) == 2:
                raise OSError(errno.ENOSPC, 'disk full')   # not a file in use: renaming aside would not help
            return orig(a, b)
        lu.os.replace = flaky
        try:
            with self.assertRaises(lu.UpdateError):
                u.apply()
        finally:
            lu.os.replace = orig
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertEqual((self.w.root / 'tools/a.py').read_text(), 'old-a')
        self.assertFalse((self.w.root / 'new.txt').exists())
        self.assertEqual(u.state()['status'], 'rolled-back')
        self.data_intact()

    # ---- files in use (Windows refuses to overwrite or delete them, but lets them be renamed) ----

    def lock(self, *rels, rename_too=False):
        """Make os.replace onto, os.unlink of (and with rename_too, os.rename of) these release files fail the way
        Windows fails on a running exe or a loaded DLL. Returns an undo function."""
        locked = {os.path.normcase(str(self.w.root / r)) for r in rels}
        o_replace, o_unlink, o_rename = lu.os.replace, lu.os.unlink, lu.os.rename

        def held(p):
            return os.path.normcase(str(p)) in locked

        def replace(a, b):
            if held(b):
                raise PermissionError(13, 'in use', str(b))
            return o_replace(a, b)

        def unlink(p, *a, **k):
            if held(p):
                raise PermissionError(13, 'in use', str(p))
            return o_unlink(p, *a, **k)

        def rename(a, b):
            if rename_too and held(a):
                raise PermissionError(13, 'in use', str(a))
            if held(a):   # the renamed file is the one in use now; its old name is free
                locked.discard(os.path.normcase(str(a)))
                locked.add(os.path.normcase(str(b)))
            return o_rename(a, b)
        lu.os.replace, lu.os.unlink, lu.os.rename = replace, unlink, rename
        # Path.unlink goes through os.unlink

        def undo():
            lu.os.replace, lu.os.unlink, lu.os.rename = o_replace, o_unlink, o_rename
        return undo

    def test_locked_file_is_renamed_aside(self):
        u = self.w.updater()
        undo = self.lock('LumenRecast.exe')
        try:
            r = u.apply()
        finally:
            undo()
        self.assertEqual(r['status'], 'updated')
        self.assertEqual(r['in_use'], 1)
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'new-exe')
        old = self.w.root / 'LumenRecast.exe.lumen-old'
        self.assertEqual(old.read_text(), 'old-exe')
        self.assertEqual(u.state()['pending_delete'], ['LumenRecast.exe.lumen-old'])
        self.data_intact()
        # the next run deletes it (nothing holds it any more)
        self.assertFalse(u.check()['update_available'])
        self.assertFalse(old.exists())
        self.assertEqual(u.state()['pending_delete'], [])

    def test_locked_aside_still_in_use_stays_listed(self):
        u = self.w.updater()
        undo = self.lock('LumenRecast.exe')
        try:
            u.apply()
            self.assertEqual(u.cleanup_old(), 0)   # the renamed file is still held
            self.assertEqual(u.state()['pending_delete'], ['LumenRecast.exe.lumen-old'])
        finally:
            undo()
        self.assertEqual(u.cleanup_old(), 1)

    def test_locked_removed_file(self):
        u = self.w.updater()
        u.apply()
        self.w.publish('0.3.0', {'LumenRecast.exe': 'v3', 'VERSION': '0.3.0'})
        undo = self.lock('tools/a.py')
        try:
            u.apply()
        finally:
            undo()
        self.assertFalse((self.w.root / 'tools/a.py').exists())
        self.assertTrue((self.w.root / 'tools/a.py.lumen-old').exists())
        u.cleanup_old()
        self.assertFalse((self.w.root / 'tools/a.py.lumen-old').exists())

    def test_rollback_with_new_file_in_use(self):
        # the rollback runs from the new python: the file it must put back is the one in use
        u = self.w.updater()
        u.apply()
        undo = self.lock('LumenRecast.exe', 'new.txt')
        try:
            u.rollback()
        finally:
            undo()
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertFalse((self.w.root / 'new.txt').exists())
        self.assertEqual(u.current_version(), '0.1.0')
        self.assertEqual(sorted(u.state()['pending_delete']), ['LumenRecast.exe.lumen-old', 'new.txt.lumen-old'])
        u.cleanup_old()
        self.assertEqual(list(self.w.root.glob('*.lumen-old')), [])
        self.data_intact()

    def test_locked_and_not_renamable_restores(self):
        u = self.w.updater()
        undo = self.lock('tools/a.py', rename_too=True)
        try:
            with self.assertRaises(lu.UpdateError):
                u.apply()
        finally:
            undo()
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertEqual((self.w.root / 'tools/a.py').read_text(), 'old-a')
        self.assertFalse((self.w.root / 'new.txt').exists())
        self.assertEqual(u.state()['status'], 'rolled-back')
        self.data_intact()

    @unittest.skipUnless(os.name == 'nt', 'a real loaded DLL: Windows only')
    def test_real_loaded_dll_windows(self):
        # no simulation: a DLL really loaded by this process, the way python314.dll is held during an update
        import ctypes
        src = next((p for p in (Path(sys.base_prefix) / 'python3.dll', Path(sys.executable).parent / 'python3.dll')
                    if p.is_file()), None)
        if src is None:
            self.skipTest('no python3.dll to copy')
        held = self.w.root / 'held.dll'
        held.write_bytes(src.read_bytes())
        h = ctypes.WinDLL(str(held))
        u = self.w.updater()
        self.w.publish('0.2.0', {'LumenRecast.exe': 'new-exe', 'VERSION': '0.2.0', 'held.dll': 'new-dll'})
        try:
            with self.assertRaises(PermissionError):   # what the old code ran into
                os.replace(self.w.root / 'VERSION', held)
            r = u.apply()
            self.assertEqual(r['status'], 'updated')
            self.assertEqual(held.read_text(), 'new-dll')
            self.assertEqual(u.cleanup_old(), 0)   # still loaded under its new name
        finally:
            ctypes.windll.kernel32.FreeLibrary.argtypes = (ctypes.c_void_p,)
            ctypes.windll.kernel32.FreeLibrary(h._handle)
        self.assertEqual(u.cleanup_old(), 1)
        self.assertFalse((self.w.root / 'held.dll.lumen-old').exists())

    def test_aside_name_taken(self):
        (self.w.root / 'LumenRecast.exe.lumen-old').write_text('older, still held')
        u = self.w.updater()
        undo = self.lock('LumenRecast.exe')
        try:
            u.apply()
        finally:
            undo()
        self.assertEqual((self.w.root / 'LumenRecast.exe.lumen-old.1').read_text(), 'old-exe')
        self.assertEqual((self.w.root / 'LumenRecast.exe.lumen-old').read_text(), 'older, still held')

    def test_cleanup_ignores_foreign_entries(self):
        u = self.w.updater()
        u._write_state(pending_delete=['lumen.ini', 'profile/save/slot0.sav.lumen-old', '../x.lumen-old',
                                       'LumenRecast.exe'])
        u.cleanup_old()
        self.data_intact()
        self.assertTrue((self.w.root / 'LumenRecast.exe').is_file())
        self.assertEqual(u.state()['pending_delete'], [])

    def test_temp_names_refused_in_manifest(self):
        for bad in ('a.lumen-new', 'bin/SDL3.dll.lumen-old', 'x.LUMEN-OLD.3'):
            with self.assertRaises(lu.UpdateError, msg=bad):
                lu.check_rel(bad)

    def test_wait_for_exit(self):
        p = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(0.5)'])
        if os.name != 'nt':   # a child stays a zombie until its parent reaps it; the launcher is no child of ours
            threading.Thread(target=p.wait, daemon=True).start()
        self.assertTrue(lu.wait_for_exit(p.pid, timeout=10))
        p.wait()
        q = subprocess.Popen([sys.executable, '-c', 'import time; time.sleep(30)'])
        try:
            self.assertFalse(lu.wait_for_exit(q.pid, timeout=0.3))
        finally:
            q.kill()
            q.wait()

    def test_main_wait_pid_writes_last_run(self):
        out = io.StringIO()
        old = sys.stdout
        sys.stdout = out
        try:
            code = lu.main(['--root', str(self.w.root), '--wait-pid', '0', 'apply'])
        finally:
            sys.stdout = old
        self.assertEqual(code, 1)
        last = json.loads((self.w.root / 'updates' / 'last-run.json').read_text(encoding='utf-8'))
        self.assertIn('error', last)

    # ---- release side ----

    def test_sign_release_checks_the_zip_key(self):
        z = self.w.tmp / 'k.zip'
        mine = mk.public_b64(self.w.key)
        make_zip(z, {'VERSION': '0.4.0', 'updater/update-pubkey.txt': mine + '\n'})
        m = mk.sign_release(z, URL, '0.4.0', self.w.key, self.w.tmp / 'out')
        self.assertEqual(m['version'], '0.4.0')
        pub = self.w.tmp / 'pub.txt'
        pub.write_text(mine)
        mk.verify(self.w.tmp / 'out' / 'update-manifest.json', pub)
        other = Ed25519PrivateKey.generate()
        with self.assertRaises(SystemExit):   # wrong key for this zip
            mk.sign_release(z, URL, '0.4.0', other, self.w.tmp / 'out2')
        with self.assertRaises(lu.UpdateError):   # not this project's release URL
            mk.sign_release(z, 'https://evil.example/r.zip', '0.4.0', self.w.key, self.w.tmp / 'out3')
        self.assertFalse((self.w.tmp / 'out3' / 'update-manifest.json').exists())

    def test_interrupted_update_recovers(self):
        u = self.w.updater()
        u.apply()
        st = u.state()
        # pretend the process died before "done": status applying, files half-new
        u._write_state(status='applying')
        (self.w.root / 'tools/a.py').write_text('half')
        u2 = self.w.updater()
        u2.recover()
        self.assertEqual((self.w.root / 'tools/a.py').read_text(), 'old-a')
        self.assertEqual(u2.state()['status'], 'rolled-back')
        self.assertEqual(st['status'], 'done')

    def test_rebuild_and_cache_flags(self):
        u = self.w.updater()
        u.apply()
        self.w.publish('0.3.0', {'VERSION': '0.3.0'}, requires_rebuild=True, shader_cache_schema=2)
        r = u.apply()
        self.assertTrue(r['requires_rebuild'])
        self.assertTrue(r['shader_cache_changed'])
        self.assertTrue(u.state()['requires_rebuild'])

    def test_no_pubkey_refuses(self):
        with self.assertRaises(lu.UpdateError):
            lu.load_pubkey(self.w.tmp / 'nokey.txt')

    def test_archive_url_must_be_project_release(self):
        m = json.loads(self.w.net[MURL])
        m['archive']['url'] = 'https://evil.example/r.zip'
        with self.assertRaises(lu.UpdateError):
            lu.parse_manifest(json.dumps(m).encode())

    def test_versions(self):
        self.assertTrue(lu.version_key('0.3.13-preview') < lu.version_key('0.4'))
        self.assertTrue(lu.version_key('v0.10.0') > lu.version_key('0.9.9'))

    def test_http_refused(self):
        with self.assertRaises(lu.UpdateError):
            lu.http_fetch('http://github.com/x')


if __name__ == '__main__':
    unittest.main()
