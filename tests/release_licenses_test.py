#!/usr/bin/env python3
"""tools/make_release.py: the licence check on a synthetic release folder, and a download from a server on this machine
that cuts the connection. No outside network, no build."""
import contextlib
import hashlib
import http.server
import io
import os
import subprocess
import sys
import tempfile
import threading
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import make_release as mr  # noqa: E402

# names collect_licenses takes from downloads and the toolchain, not from the repository
DOWNLOADED = {'hactool-LICENSE.txt', 'SDL3-LICENSE.txt', 'opus-COPYING.txt', 'ninja-COPYING.txt', 'MacNativeGames-LICENSE.txt',
              'vulkan-headers-LICENSE.txt', 'vulkan-loader-LICENSE.txt', 'vulkan-memory-allocator-LICENSE.txt',
              'zstd-LICENSE.txt', 'libvpx-LICENSE.txt', 'libvpx-PATENTS.txt', 'llvm-mingw-LICENSE.txt',
              'Tcl-Tk-license.terms'}
REPO = dict((name, path) for path, name in mr.REPO_LICENSES)


def required():
    names = set(mr.OTHER_LICENSES)
    for table in (mr.BIN_LICENSES, mr.THIRD_PARTY_LICENSES):
        for texts in table.values():
            names.update(texts)
    return names


def put(path, text='text\n'):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding='utf-8')


def release(out):
    for rel in mr.IN_PLACE_LICENSES:
        put(out / rel)
    for name in required():
        put(out / 'licenses' / name)
    for name in mr.BIN_LICENSES:
        put(out / 'bin' / name)
    for name in mr.THIRD_PARTY_LICENSES:
        put(out / 'runtime' / 'third_party' / name / 'a.h')
    wheel(out, 'numpy-2.5.4', ['LICENSE.txt', 'numpy/ma/LICENSE'])


def wheel(out, name, texts):
    dist = out / 'python' / 'Lib' / 'site-packages' / f'{name}.dist-info'
    put(dist / 'METADATA', 'Name: x\n' + ''.join(f'License-File: {t}\n' for t in texts) + '\nLicense-File: from the readme\n')
    for t in texts:
        put(dist / 'licenses' / t)
    return dist


class ReleaseFolder(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.out = Path(tmp.name)
        release(self.out)

    def assertProblem(self, text):
        problems = mr.license_problems(self.out)
        self.assertEqual(len(problems), 1, problems)
        self.assertIn(text, problems[0])
        with self.assertRaises(SystemExit) as e:
            mr.check_licenses(self.out)
        self.assertIn(text, str(e.exception))

    def test_complete(self):
        self.assertEqual(mr.license_problems(self.out), [])
        mr.check_licenses(self.out)

    def test_each_text_is_required(self):
        for rel in [*mr.IN_PLACE_LICENSES, *(f'licenses/{n}' for n in required())]:
            for content in (None, ' \n'):
                with self.subTest(rel=rel, content=content):
                    p = self.out / rel
                    p.unlink()
                    if content is not None:
                        put(p, content)
                    self.assertTrue([x for x in mr.license_problems(self.out) if x.startswith(rel + ':')])
                    put(p)

    def test_rust_library_needs_its_texts(self):
        put(self.out / 'runtime' / 'liblumen_rt.a')   # make_release.py --rust
        self.assertEqual({p.split(':')[0] for p in mr.license_problems(self.out)},
                         {f'licenses/{n}' for n in mr.RUST_LICENSES.values()})
        for name in mr.RUST_LICENSES.values():
            put(self.out / 'licenses' / name)
        self.assertEqual(mr.license_problems(self.out), [])

    def test_unknown_program(self):
        put(self.out / 'bin' / 'new.dll')
        self.assertProblem('bin/new.dll: no licence listed')

    def test_unknown_third_party_folder(self):
        put(self.out / 'runtime' / 'third_party' / 'newlib' / 'new.h')
        self.assertProblem('runtime/third_party/newlib: no licence listed')

    def test_wheel_without_its_text(self):
        (wheel(self.out, 'lz4-4.4.5', ['LICENSE']) / 'licenses' / 'LICENSE').unlink()
        self.assertProblem('lz4-4.4.5.dist-info/licenses/LICENSE: missing')

    def test_wheel_that_names_no_text(self):
        wheel(self.out, 'new-1.0', [])
        self.assertProblem('new-1.0.dist-info: names no licence file')

    def test_not_shipped(self):
        for rel in ('shader-prep/ooz/ooz.pyd', 'x/ooz.dll', 'x/nvngx_dlss.dll', 'x/nvngx_dlssg.dll',
                    'x/sl.interposer.dll', 'tools/ultrawide_layout.py', 'runtime/third_party/streamline/sl_nvperf.h'):
            with self.subTest(rel=rel):
                put(self.out / rel)
                self.assertTrue([x for x in mr.license_problems(self.out) if x == f'{rel}: must not be in a release'])
                (self.out / rel).unlink()
        put(self.out / 'shader-prep' / 'ooz_fetch.py')   # our own downloader is shipped
        self.assertEqual(mr.license_problems(self.out), [])


class Repository(unittest.TestCase):
    def test_every_required_text_has_a_source(self):
        self.assertEqual(required() - set(REPO) - DOWNLOADED, set())
        self.assertEqual(set(REPO) - required(), set(), 'collected but not required')

    def test_sources_exist(self):
        for path in REPO.values():
            self.assertTrue((ROOT / path).read_bytes().strip(), path)

    def test_third_party_folders_are_listed(self):
        folders = {p.name for p in (ROOT / 'runtime' / 'third_party').iterdir() if p.is_dir()}
        self.assertEqual(folders, set(mr.THIRD_PARTY_LICENSES))

    def test_tracked_licence_files_are_released(self):
        tracked = subprocess.run(['git', '-C', str(ROOT), 'ls-files'], check=True, capture_output=True, text=True).stdout.split('\n')
        texts = {p for p in tracked if p.rsplit('/', 1)[-1].upper().startswith(('LICENSE', 'COPYING', 'NOTICE', 'PATENTS'))}
        same_text = {'launcher-lumen/third_party/imgui/LICENSE.txt': 'runtime/third_party/imgui/LICENSE.txt',
                     'runtime/third_party/FidelityFX/LICENSE-FidelityFX-SDK.txt': 'runtime/third_party/FidelityFX/LICENSE.txt'}
        for a, b in same_text.items():
            self.assertEqual((ROOT / a).read_bytes(), (ROOT / b).read_bytes(), a)
        self.assertEqual(texts - set(REPO.values()) - set(mr.IN_PLACE_LICENSES) - set(same_text), set())

    def test_notices_name_every_text(self):
        notices = (ROOT / 'THIRD_PARTY_NOTICES.md').read_text(encoding='utf-8')
        for name in required() | set(mr.RUST_LICENSES.values()):
            self.assertIn(f'| `{name}` |', notices)


class Download(unittest.TestCase):
    BODY = bytes(range(256)) * 12_000

    def fetch(self, cut, ranges=True, length=True):
        """mr.fetch of BODY from a server that closes after `cut` bytes of each answer: (the file's bytes, the start
        offsets asked for)."""
        body, asked = self.BODY, []

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                start = int((self.headers.get('Range') or 'bytes=0-')[6:-1])
                asked.append(start)
                part = body[start:] if ranges else body
                self.send_response(206 if start and ranges else 200)
                if length:
                    self.send_header('Content-Length', str(len(part)))
                self.end_headers()
                self.wfile.write(part[:cut])

            def log_message(self, *a):
                pass
        with http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler) as server, tempfile.TemporaryDirectory() as t:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            pin = (f'http://127.0.0.1:{server.server_port}/f.zip', hashlib.sha256(body).hexdigest())
            try:
                with mock.patch.multiple(mr, DL=Path(t), PINS={'f': pin}), mock.patch.object(mr.time, 'sleep'), \
                        mock.patch.dict(os.environ, {'no_proxy': '127.0.0.1'}), contextlib.redirect_stdout(io.StringIO()):
                    return mr.fetch('f').read_bytes(), asked
            finally:
                server.shutdown()

    def test_cut_download_is_resumed(self):
        """http.client ends a body that is cut short like a whole one: no error, only fewer bytes."""
        cut, whole = 2_000_000, len(self.BODY)
        self.assertEqual(self.fetch(cut), (self.BODY, [0, cut]))
        self.assertEqual(self.fetch(whole), (self.BODY, [0]))
        self.assertEqual(self.fetch(whole, length=False), (self.BODY, [0]))   # nothing to compare with

    def test_server_without_ranges_that_always_cuts(self):
        with self.assertRaisesRegex(ConnectionError, 'cut after 2000000 of 3072000 bytes'):
            self.fetch(2_000_000, ranges=False)


if __name__ == '__main__':
    unittest.main()
