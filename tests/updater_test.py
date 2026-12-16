#!/usr/bin/env python3
"""Synthetic tests of updater/lumen_updater.py: no network, keys made on the fly."""
import base64
import io
import json
import sys
import tempfile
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
        self.tmp = Path(tmp)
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
                raise PermissionError('locked')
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
