#!/usr/bin/env python3
"""Synthetic tests of updater/lumen_updater.py: no network, keys made on the fly."""
import base64
import errno
import http.client
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import types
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

    def test_state_without_status_is_damaged(self):
        u = self.w.updater()
        u.dir.mkdir(parents=True, exist_ok=True)
        for text in ('{}', '{"status": "half"}', '{"version": "1.0.0"}'):
            u.state_path.write_text(text)
            self.assertEqual(u.state(), {'status': 'damaged'}, text)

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

    # ---- the launcher's button ----

    def run_main(self, *args):
        """main() on the test's release folder, key and network: (exit code, the JSON it printed)."""
        real, out, old = lu.http_fetch, io.StringIO(), sys.stdout
        pub = self.w.tmp / 'pub.txt'
        pub.write_text(base64.b64encode(self.w.pub).decode())
        lu.http_fetch = lambda url, dest=None, limit=0: self.w.fetch(url, dest, limit)
        sys.stdout = out
        try:
            code = lu.main(['--root', str(self.w.root), '--manifest-url', MURL, '--pubkey', str(pub), *args])
        finally:
            lu.http_fetch, sys.stdout = real, old
        return code, json.loads(out.getvalue())

    def test_commands_of_the_button(self):
        code, r = self.run_main('check')
        self.assertEqual((code, r['latest'], r['size']), (10, '0.2.0', len(self.w.net[URL])))
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        code, r = self.run_main('download')
        self.assertEqual((code, r), (0, {'status': 'downloaded', 'version': '0.2.0'}))
        self.assertFalse((self.w.root / 'updates' / 'last-run.json').exists())
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        archive = self.w.net.pop(URL)   # apply takes the downloaded file: nothing is fetched twice
        code, r = self.run_main('apply')
        self.assertEqual((code, r['status']), (0, 'updated'))
        self.assertEqual(json.loads((self.w.root / 'updates' / 'last-run.json').read_text(encoding='utf-8'))['to'], '0.2.0')
        self.assertFalse((self.w.root / 'updates' / 'download').exists())
        self.w.net[URL] = archive
        self.assertEqual(self.run_main('check')[0], 0)
        self.assertEqual(self.run_main('download'), (0, {'status': 'up-to-date', 'version': '0.2.0'}))
        self.data_intact()

    def test_wrong_download_is_fetched_again(self):
        u = self.w.updater()
        u.download()
        (u.download_dir / 'release.zip').write_bytes(b'x' * len(self.w.net[URL]))
        self.assertEqual(u.apply()['status'], 'updated')
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'new-exe')

    def test_failed_download_leaves_nothing(self):
        self.w.net[URL] = self.w.net[URL][:-1] + b'!'
        u = self.w.updater()
        with self.assertRaises(lu.UpdateError):
            u.download()
        self.assertFalse(u.download_dir.exists())
        real = lu.shutil.disk_usage
        need = sum(f['size'] for f in json.loads(self.w.net[MURL])['files']) + len(self.w.net[URL])
        lu.shutil.disk_usage = lambda p: type(real(p))(need, 1, need - 1)
        u.fetch = lambda url, dest=None, limit=0: self.fail('downloaded') if dest else self.w.fetch(url)
        try:
            with self.assertRaisesRegex(lu.UpdateError, lu.NO_SPACE):
                u.download()
        finally:
            lu.shutil.disk_usage = real

    def http_answer(self, body, length):
        """lu.http_fetch's answer for a body and a Content-Length header (None: no header), without a network."""
        head = 'HTTP/1.1 200 OK\r\n' + ('' if length is None else f'Content-Length: {length}\r\n') + '\r\n'
        r = http.client.HTTPResponse(types.SimpleNamespace(makefile=lambda *a: io.BytesIO(head.encode() + body)))
        r.begin()
        r.geturl = lambda: 'https://example.invalid/x'
        return r

    def test_cut_connection_is_not_a_wrong_file(self):
        """http.client ends a body that is cut short like a whole one: no error, only fewer bytes."""
        real, dest = lu.urllib.request.urlopen, self.w.tmp / 'x.zip'
        body = b'x' * 3_000_000
        m = {'archive': {'url': 'https://example.invalid/x', 'size': len(body), 'sha256': lu.hashlib.sha256(body).hexdigest()}}
        try:
            lu.urllib.request.urlopen = lambda *a, **k: self.http_answer(body[:1_500_000], len(body))
            with self.assertRaisesRegex(lu.UpdateError, 'download failed: the connection was cut after 1500000 of 3000000'):
                lu.Updater(self.w.root, pubkey=self.w.pub)._fetch_archive(m, dest)
            with self.assertRaisesRegex(lu.UpdateError, 'download failed'):
                lu.http_fetch('https://example.invalid/x', limit=len(body))
            for length in (len(body), None):   # whole, with the header and without
                lu.urllib.request.urlopen = lambda *a, **k: self.http_answer(body, length)
                lu.Updater(self.w.root, pubkey=self.w.pub)._fetch_archive(m, dest)
            # a whole answer that is another file, and a short one without the header, still fail the check
            for wrong in (self.http_answer(b'y' * len(body), len(body)), self.http_answer(body[:-1], None)):
                lu.urllib.request.urlopen = lambda *a, **k: wrong
                with self.assertRaisesRegex(lu.UpdateError, 'does not match the manifest'):
                    lu.Updater(self.w.root, pubkey=self.w.pub)._fetch_archive(m, dest)
        finally:
            lu.urllib.request.urlopen = real

    def test_only_the_backup_for_the_rollback_stays(self):
        u = self.w.updater()
        u.apply()
        first = u.state()['backup']
        for n in ('backup-mine', 'other'):   # the first one looks like a backup, the second one does not
            (u.dir / n).mkdir()
            (u.dir / n / 'f').write_text('x')
        self.w.publish('0.3.0', {'LumenRecast.exe': 'v3', 'VERSION': '0.3.0'})
        u.apply()
        last = u.state()['backup']
        self.assertNotEqual(first, last)
        self.assertEqual([p.name for p in u.dir.glob('backup-*')], [last])
        self.assertTrue((u.dir / 'other' / 'f').is_file())
        u.rollback()
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'new-exe')
        self.data_intact()

    def test_failed_update_leaves_no_backup(self):
        u = self.w.updater()
        undo = self.lock('tools/a.py', rename_too=True)
        try:
            for _ in range(2):
                with self.assertRaisesRegex(lu.UpdateError, 'previous version restored'):
                    u.apply()
        finally:
            undo()
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertEqual(list(u.dir.glob('backup-*')), [])
        self.interrupt(u, 1)
        with self.assertRaises(KeyboardInterrupt):
            u.apply()
        self.assertEqual(len(list(u.dir.glob('backup-*'))), 1)
        self.assertEqual(self.w.updater().recover(), 'applying')
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertEqual(list(u.dir.glob('backup-*')), [])

    def test_backup_stays_until_the_restore_has_worked(self):
        u = self.w.updater()

        def broken(bdir, journal):
            raise OSError(errno.EIO, 'read error')
        undo, u._restore = self.lock('tools/a.py', rename_too=True), broken
        try:
            with self.assertRaises(OSError):
                u.apply()
        finally:
            undo()
        self.assertEqual(u.state()['status'], 'applying')
        self.assertEqual([p.name for p in u.dir.glob('backup-*')], [u.state()['backup']])
        self.w.updater().recover()   # the next run puts the old files back from it
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.data_intact()

    def test_backups_stay_when_in_doubt(self):
        u = self.w.updater()
        u.apply()
        old = u.dir / 'backup-old'
        old.mkdir()
        for status in ('damaged', 'applying', 'rolling-back', 'rolled-back'):
            u._write_state(status=status)
            self.assertEqual(u.cleanup_backups(), 0, status)
        u._write_state(status='done')
        self.edit_journal(u, lambda j: j['entries'].append({'path': 'lost.txt', 'existed': True}))
        self.assertEqual(u.cleanup_backups(), 0)   # the backup in use is not whole
        u._write_state(status='damaged')
        u.apply()   # a repair of the same version: its own backup holds the damaged files
        self.assertTrue(old.is_dir())
        self.assertEqual(len(list(u.dir.glob('backup-*'))), 3)

    @unittest.skipIf(os.name == 'nt', 'links need rights on Windows')
    def test_cleanup_does_not_follow_a_link(self):
        u = self.w.updater()
        (u.dir).mkdir()
        (u.dir / 'backup-link').symlink_to(self.w.root / 'mods', target_is_directory=True)
        u.apply()
        self.data_intact()

    def test_rollback_undoes_an_interrupted_update(self):
        u = self.w.updater()
        self.interrupt(u, 1)
        with self.assertRaises(KeyboardInterrupt):
            u.apply()
        self.assertEqual(self.w.updater().rollback(), {'status': 'rolled-back', 'version': '0.1.0'})
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        with self.assertRaises(lu.UpdateError):
            self.w.updater().rollback()

    def test_busy_folder_still_opens_the_launcher(self):
        """The launcher that started this run has quit: it must come back and say why nothing happened."""
        real, seen = lu.relaunch, []
        lu.relaunch = lambda root: seen.append(root)
        gone = subprocess.Popen([sys.executable, '-c', ''])
        gone.wait()
        try:
            with lu.FolderLock(self.w.root):
                code, r = self.run_main('--wait-pid', str(gone.pid), '--relaunch', 'apply')
        finally:
            lu.relaunch = real
        self.assertEqual((code, len(seen)), (1, 1))
        last = json.loads((self.w.root / 'updates' / 'last-run.json').read_text(encoding='utf-8'))
        self.assertEqual(last['error'], r['error'])

    def test_launcher_knows_the_error_texts(self):
        """launcher-lumen/update_result.hpp turns parts of the updater's messages into the player's words."""
        hpp = (ROOT / 'launcher-lumen' / 'update_result.hpp').read_text(encoding='utf-8')
        parts = re.findall(r'has\("([^"]+)"\)', hpp)
        self.assertGreater(len(parts), 15)
        src = (ROOT / 'updater' / 'lumen_updater.py').read_text(encoding='utf-8')
        foreign = {'download failed: HTTP Error 404', 'download failed: HTTP Error',   # urllib's words after ours
                   'Errno 13', 'WinError 5]', 'WinError 32]'}                          # the system's
        for p in parts:
            self.assertTrue(p in src or p in foreign, p)
        self.assertIn('download failed: {', src)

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

    def test_case_change_keeps_the_new_file(self):
        """bin/SDL3.dll of the old release and Bin/SDL3.dll of the new one are one file on Windows."""
        u = self.w.updater()
        self.w.publish('0.2.0', {'VERSION': '0.2.0', 'bin/SDL3.dll': 'one', 'bin/same.dll': 'same', 'bin/gone.dll': 'x'})
        u.apply()
        self.w.publish('0.3.0', {'VERSION': '0.3.0', 'Bin/SDL3.dll': 'two', 'Bin/same.dll': 'same'})
        r = u.apply()
        self.assertEqual(r['removed'], 1)   # bin/gone.dll only
        self.assertEqual((self.w.root / 'Bin/SDL3.dll').read_text(), 'two')
        self.assertEqual((self.w.root / 'Bin/same.dll').read_text(), 'same')
        self.assertFalse((self.w.root / 'bin/gone.dll').exists())
        u.rollback()
        self.assertEqual((self.w.root / 'bin/SDL3.dll').read_text(), 'one')
        self.assertEqual((self.w.root / 'bin/same.dll').read_text(), 'same')

    def interrupt(self, u, after):
        """The process dies (nothing is caught) at the file number `after` that u puts in place."""
        put, calls = u._put, []

        def dying(src, t):
            calls.append(t)
            if len(calls) > after:
                raise KeyboardInterrupt
            put(src, t)
        u._put = dying

    def test_interrupted_rollback_is_finished(self):
        for again in ('check', 'rollback'):
            with self.subTest(again), tempfile.TemporaryDirectory() as t:
                w = World(t)
                for n in ('a', 'b', 'c'):
                    (w.root / n).write_text('old')
                (w.root / 'VERSION').write_text('0.1.0')
                w.publish('0.2.0', {'a': 'new', 'b': 'new', 'c': 'new', 'VERSION': '0.2.0'})
                u = w.updater()
                u.apply()
                self.interrupt(u, 1)
                with self.assertRaises(KeyboardInterrupt):
                    u.rollback()
                self.assertEqual(u.state()['status'], 'rolling-back')
                r = getattr(w.updater(), again)()
                self.assertEqual(r.get('version', r.get('current')), '0.1.0')
                self.assertEqual([(w.root / n).read_text() for n in 'abc'], ['old'] * 3)
                self.assertEqual(w.updater().state()['status'], 'rolled-back')

    def test_interrupted_apply_is_undone(self):
        u = self.w.updater()
        self.interrupt(u, 1)
        with self.assertRaises(KeyboardInterrupt):
            u.apply()
        self.assertEqual(u.state()['status'], 'applying')
        self.assertTrue(self.w.updater().check()['update_available'])
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertEqual((self.w.root / 'tools/a.py').read_text(), 'old-a')
        self.data_intact()

    def edit_journal(self, u, change):
        p = u.dir / u.state()['backup'] / 'journal.json'
        j = json.loads(p.read_text())
        change(j)
        p.write_text(json.dumps(j))

    def test_journal_paths_are_checked(self):
        outside = self.w.tmp / 'outside.txt'
        outside.write_text('mine')
        for bad in ('../outside.txt', 'lumen.ini', 'profile/save/slot0.sav', str(outside), 5, None):
            u = self.w.updater()
            u.dir.mkdir(exist_ok=True)
            if u.state().get('status') != 'done':
                u.apply()
            self.edit_journal(u, lambda j: j['entries'].append({'path': bad, 'existed': False}))
            with self.assertRaises(lu.UpdateError, msg=bad):
                u.rollback()
            self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'new-exe')   # nothing half done
            self.assertEqual(outside.read_text(), 'mine')
            self.data_intact()
            self.edit_journal(u, lambda j: j['entries'].pop())

    def test_backup_folder_stays_inside_updates(self):
        u = self.w.updater()
        u.apply()
        for bad in ('../profile', 'backup-/../../x', '', 7, 'staging'):
            u._write_state(backup=bad)
            with self.assertRaises(lu.UpdateError, msg=bad):
                u.rollback()

    def test_cut_repair_of_an_older_updater_stays_damaged(self):
        u = self.w.updater()
        u.apply()
        u._write_state(status='damaged')
        (self.w.root / 'tools/a.py').write_text('half')
        u.apply()

        def old_journal(j):   # as v0.4.0 wrote a repair: the same version twice and no "damaged"
            j['from'] = j['to']
            j.pop('damaged', None)
            j.pop('damaged_version', None)
        self.edit_journal(u, old_journal)
        u._write_state(status='applying', journal_backup=None)
        u2 = self.w.updater()
        u2.recover()
        self.assertEqual(u2.state()['status'], 'damaged')
        self.assertTrue(u2.check()['update_available'])

    def test_unreadable_version(self):
        u = self.w.updater()
        for data in (b'', b'broken', b'\xff'):
            (self.w.root / 'VERSION').write_bytes(data)
            with self.assertRaisesRegex(lu.UpdateError, 'bad version in VERSION'):
                u.check()
        u._write_state(status='damaged')
        self.assertTrue(u.check()['update_available'])
        self.assertEqual(u.apply()['status'], 'updated')
        self.assertEqual(u.current_version(), '0.2.0')
        self.data_intact()

    def test_damaged_state_installs_again(self):
        """An interrupted update whose backup is lost, or an unreadable state file: the same version is offered again."""
        u = self.w.updater()
        u.apply()
        for how in ('state', 'journal'):
            (self.w.root / 'tools/a.py').write_text('half')
            if how == 'state':
                u.state_path.write_text('{"status": "appl')
            else:
                u._write_state(status='applying')
                (u.dir / u.state()['backup'] / 'journal.json').write_text('')
            self.assertTrue(u.check()['update_available'], how)
            self.assertEqual(u.apply()['status'], 'updated')
            self.assertEqual((self.w.root / 'tools/a.py').read_text(), 'new-a')
            self.assertFalse(u.check()['update_available'])
        self.data_intact()

    def test_damaged_installed_manifest_deletes_nothing(self):
        u = self.w.updater()
        u.apply()
        self.w.publish('0.3.0', {'LumenRecast.exe': 'v3', 'VERSION': '0.3.0'})
        for text in ('', '[1]', '{"version": "0.2.0", "files": [{"path": "../x"}]}'):
            u.installed_path.write_text(text)
            self.assertEqual(u.check()['current'], '0.2.0')   # from VERSION
        self.assertEqual(u.apply()['removed'], 0)
        self.assertTrue((self.w.root / 'tools/a.py').is_file())

    def test_release_unpacked_by_hand_over_an_update(self):
        u = self.w.updater()
        u.apply()
        by_hand = {'LumenRecast.exe': 'v5', 'tools/a.py': 'v5-a', 'VERSION': '0.5.0+abc1234\n', 'v5.txt': 'x'}
        for n, d in by_hand.items():
            (self.w.root / n).write_bytes(d.encode())
        self.w.publish('0.5.0', by_hand)
        self.assertEqual(u.current_version(), '0.5.0+abc1234')
        self.assertFalse(u.check()['update_available'])
        with self.assertRaisesRegex(lu.UpdateError, r'nothing to roll back: version 0\.5\.0.*\(0\.2\.0\)'):
            u.rollback()
        self.assertEqual(u.state()['status'], 'done')
        for n, d in by_hand.items():
            self.assertEqual((self.w.root / n).read_bytes(), d.encode(), n)
        # the next update by button works, deletes nothing by the old list, and can be undone
        self.w.publish('0.6.0', {'LumenRecast.exe': 'v6', 'VERSION': '0.6.0'})
        self.assertEqual((u.apply()['removed'], u.current_version()), (0, '0.6.0'))
        self.assertEqual(u.rollback(), {'status': 'rolled-back', 'version': '0.5.0+abc1234'})
        for n, d in by_hand.items():
            self.assertEqual((self.w.root / n).read_bytes(), d.encode(), n)
        self.data_intact()

    def test_release_unpacked_by_hand_over_an_interrupted_update(self):
        for again in ('check', 'rollback'):
            with self.subTest(again), tempfile.TemporaryDirectory() as t:
                w = World(t)
                (w.root / 'tools').mkdir(exist_ok=True)
                (w.root / 'VERSION').write_text('0.1.0')
                w.publish('0.2.0', {'LumenRecast.exe': 'v2', 'tools/a.py': 'v2-a', 'VERSION': '0.2.0'})
                u = w.updater()
                self.interrupt(u, 2)
                with self.assertRaises(KeyboardInterrupt):
                    u.apply()
                by_hand = {'LumenRecast.exe': 'v5', 'tools/a.py': 'v5-a', 'VERSION': '0.5.0'}
                for n, d in by_hand.items():
                    (w.root / n).write_text(d)
                u = w.updater()
                if again == 'check':
                    self.assertEqual(u.check()['current'], '0.5.0')
                else:
                    with self.assertRaisesRegex(lu.UpdateError, 'nothing to roll back'):
                        u.rollback()
                self.assertEqual({n: (w.root / n).read_text() for n in by_hand}, by_hand)
                self.assertEqual((u.state()['status'], list(u.dir.glob('backup-*'))), ('replaced', []))

    def test_repair_of_a_cut_update_deletes_dropped_files(self):
        u = self.w.updater()
        u.apply()
        kept = u.installed_path.read_bytes()
        self.w.publish('0.3.0', {'LumenRecast.exe': 'v3', 'VERSION': '0.3.0'})
        u.apply()
        # the power went between VERSION and the manifest, before the delete was on the disk, and the backup is lost
        u.installed_path.write_bytes(kept)
        (self.w.root / 'tools/a.py').write_text('new-a')
        u._write_state(status='applying')
        shutil.rmtree(u.dir / u.state()['backup'])
        self.assertTrue(u.check()['update_available'])
        self.assertGreater(u.apply()['removed'], 0)
        self.assertFalse((self.w.root / 'tools/a.py').exists())

    def damaged(self, t, first):
        """0.3.0 half installed, over 0.2.0 made by the button or (first) by hand, and its backup lost."""
        w = World(t)
        old = {'VERSION': '0.2.0', 'a.txt': 'a2', 'b.txt': 'b2'}
        if first:
            for n, d in old.items():
                (w.root / n).write_text(d)
        else:
            w.publish('0.2.0', old)
            w.updater().apply()
        w.publish('0.3.0', {'VERSION': '0.3.0', 'a.txt': 'a3', 'b.txt': 'b3'})
        u = w.updater()
        self.interrupt(u, 1)
        with self.assertRaises(KeyboardInterrupt):
            u.apply()
        self.assertEqual([(w.root / n).read_text() for n in ('VERSION', 'a.txt', 'b.txt')], ['0.3.0', 'a2', 'b2'])
        shutil.rmtree(u.dir / u.state()['backup'])
        self.assertTrue(w.updater().check()['update_available'])
        return w

    def test_failed_repair_is_offered_again(self):
        def cut(u):
            self.interrupt(u, 1)
            with self.assertRaises(KeyboardInterrupt):
                u.apply()

        def cut_and_go_back(u):
            cut(u)
            del u._put
            self.assertEqual(u.rollback()['status'], 'rolled-back')

        def fail(u):
            put = u._put

            def full(src, t):
                if src.parent.name == 'files' and src.parent.parent.name == 'staging' and t.name == 'b.txt':
                    raise OSError(errno.ENOSPC, 'No space left on device')
                put(src, t)
            u._put = full
            with self.assertRaisesRegex(lu.UpdateError, 'previous version restored'):
                u.apply()

        def fail_at_version(u):   # cut before VERSION, which is still that of the update cut first
            self.interrupt(u, 0)
            with self.assertRaises(KeyboardInterrupt):
                u.apply()

        for first in (False, True):
            for to in ('0.3.0', '0.4.0'):
                for how in (cut, cut_and_go_back, fail, fail_at_version):
                    with self.subTest(how.__name__, first=first, to=to), tempfile.TemporaryDirectory() as t:
                        w = self.damaged(t, first)
                        new = {'VERSION': to, 'a.txt': 'a' + to, 'b.txt': 'b' + to}
                        w.publish(to, new)
                        how(w.updater())
                        u = w.updater()
                        self.assertTrue(u.check()['update_available'])
                        self.assertEqual(u.state()['status'], 'damaged')
                        self.assertEqual(u.apply()['status'], 'updated')
                        self.assertEqual({n: (w.root / n).read_text() for n in new}, new)
                        self.assertFalse(u.check()['update_available'])

    def test_repair_is_not_undone(self):
        """Its backup holds the damaged files."""
        with tempfile.TemporaryDirectory() as t:
            w = self.damaged(t, False)
            u = w.updater()
            u.apply()
            self.assertEqual((u.state()['from_version'], u.state()['to_version']), ('0.3.0', '0.3.0'))
            with self.assertRaisesRegex(lu.UpdateError, 'nothing to roll back: the last update repaired'):
                u.rollback()
            self.assertEqual((w.root / 'b.txt').read_text(), 'b3')
            self.assertFalse(u.check()['update_available'])

    def test_damaged_version_file_keeps_the_manifest(self):
        u = self.w.updater()
        u.apply()
        for damage in (lambda v: v.write_bytes(b'\xff\0\0'), lambda v: v.write_text(''), lambda v: v.unlink()):
            damage(self.w.root / 'VERSION')
            self.assertEqual(u.check()['current'], '0.2.0')
        self.assertEqual(u.rollback()['version'], '0.1.0')

    def test_second_run_is_refused(self):
        u = self.w.updater()
        plain, seen = u.fetch, []

        def fetch(url, dest=None, limit=0):
            if dest is not None:
                for cmd in ('check', 'apply', 'rollback', 'cleanup'):
                    with self.assertRaises(lu.UpdateBusy):
                        getattr(self.w.updater(), cmd)()
                code = subprocess.run([sys.executable, str(ROOT / 'updater' / 'lumen_updater.py'), '--root',
                                       str(self.w.root), 'rollback'], stdout=subprocess.DEVNULL).returncode
                seen.append(code)
            return plain(url, dest, limit)
        u.fetch = fetch
        self.assertEqual(u.apply()['status'], 'updated')
        self.assertEqual(seen, [1])
        self.assertFalse((u.dir / 'last-run.json').exists())   # left to the run that holds the folder
        self.assertEqual(u.rollback()['status'], 'rolled-back')   # the lock is free again

    def test_windows_names_refused(self):
        for bad in ('CON', 'x/nul.txt', 'a/Com1', 'LPT9.log', 'lumen.ini.', 'profile./a', 'mods /a', 'a?b', 'a\tb', 'a|b'):
            with self.assertRaises(lu.UpdateError, msg=bad):
                lu.check_rel(bad)
        for good in ('console.py', 'com/a', 'com10.txt', 'llvm/include/c++/v1/__config', '.gitignore', 'a b/c.d.e'):
            lu.check_rel(good)

    def test_no_space_is_known_before_any_change(self):
        u = self.w.updater()
        real = lu.shutil.disk_usage
        lu.shutil.disk_usage = lambda p: type(real(p))(100, 99, 1)
        try:
            with self.assertRaises(lu.UpdateError) as e:
                u.apply()
        finally:
            lu.shutil.disk_usage = real
        self.assertEqual(str(e.exception), lu.NO_SPACE)
        self.assertEqual(list(u.dir.glob('backup-*')), [])
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')

    def test_failed_backup_leaves_nothing(self):
        u, copy = self.w.updater(), lu.copy_synced

        def full(src, dst):
            if dst.name == 'a.py':
                raise OSError(errno.ENOSPC, 'disk full')
            copy(src, dst)
        lu.copy_synced = full
        try:
            with self.assertRaises(OSError):
                u.apply()
        finally:
            lu.copy_synced = copy
        self.assertEqual([p.name for p in u.dir.iterdir()], ['install.lock'])
        self.assertEqual((self.w.root / 'LumenRecast.exe').read_text(), 'old-exe')
        self.assertEqual(u.apply()['status'], 'updated')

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
