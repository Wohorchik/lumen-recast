#!/usr/bin/env python3
"""Lumen Recast updater: replaces the release files from a signed manifest, with a rollback.

Nothing here runs by itself: the launcher (or the player) starts it with a command.
    lumen_updater.py --root <release folder> check
    lumen_updater.py --root <release folder> apply
    lumen_updater.py --root <release folder> rollback
    lumen_updater.py --root <release folder> status
    lumen_updater.py --root <release folder> --wait-pid <launcher pid> [--relaunch] apply
It never touches the player's data (PROTECTED below) and never contacts anything but the release URLs.
Trust comes from an Ed25519 signature over the raw bytes of update-manifest.json (public key: update-pubkey.txt);
without a key file the updater refuses to install anything. Exit codes: 0 done / up to date, 10 an update exists
(check), 1 failure. See docs/updater.md.

Files in use: Windows cannot overwrite or delete a running exe, a loaded DLL or .pyd (the updater itself runs from
python\\python.exe and loads python314.dll and cryptography's .pyd), but it can rename them. A file that refuses to be
replaced or deleted is renamed to <name>.lumen-old first (the program that holds it keeps running from the renamed
file), the new file takes its name, and the .lumen-old files are deleted by the next run of the updater, once nothing
holds them. --wait-pid lets the launcher start the updater and quit: the update starts when the launcher is gone.
"""
import argparse
import base64
import errno
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath

HERE = Path(__file__).resolve().parent
RELEASES = 'https://github.com/Wohorchik/lumen-recast/releases/'
DEFAULT_MANIFEST_URL = RELEASES + 'latest/download/update-manifest.json'
ARCHIVE_PREFIX = RELEASES + 'download/'
MAX_MANIFEST = 4 << 20
MAX_ARCHIVE = 8 << 30
UPDATES_DIR = 'updates'
NEW_SUFFIX = '.lumen-new'   # a file being written, renamed over its target once complete
OLD_SUFFIX = '.lumen-old'   # a file that was in use, renamed out of the way; deleted by a later run
LAUNCHER = 'LumenRecast.exe'

# Player data and the locally built game: never replaced, never deleted, never allowed in a manifest.
PROTECTED_TOP = {'build', 'profile', 'mods', 'logs', 'romfs', 'exefs', 'slots', 'backups', UPDATES_DIR}
PROTECTED_NAMES = {'lumen.ini', 'totk.ini', 'config.local.toml', 'nvngx_dlss.dll'}
PROTECTED_SUFFIX = ('.sav',)


class UpdateError(Exception):
    pass


NO_SPACE = 'not enough free disk space for the update; free some space and update again'


def error_text(e):
    """The message for a failed file operation."""
    return NO_SPACE if getattr(e, 'errno', None) == errno.ENOSPC else str(e)


def is_protected(rel):
    parts = PurePosixPath(rel).parts
    low = [p.lower() for p in parts]
    return (low[0] in PROTECTED_TOP or low[-1] in PROTECTED_NAMES
            or low[-1].endswith(PROTECTED_SUFFIX))


def is_updater_temp(name):
    """<name>.lumen-new and <name>.lumen-old[.N]: the updater's own temporary names, never release files."""
    return bool(re.search(r'\.lumen-(new|old)(\.\d+)?$', name, re.IGNORECASE))


def check_rel(rel):
    if not isinstance(rel, str) or not rel or '\\' in rel or '\0' in rel or ':' in rel:
        raise UpdateError(f'bad path in manifest: {rel!r}')
    p = PurePosixPath(rel)
    if p.is_absolute() or any(x in ('', '.', '..') for x in p.parts) or str(p) != rel:
        raise UpdateError(f'bad path in manifest: {rel!r}')
    if is_updater_temp(p.name):
        raise UpdateError(f'manifest names an updater temporary file: {rel}')
    if is_protected(rel):
        raise UpdateError(f'manifest touches protected path: {rel}')


def check_rel_aside(rel):
    """A pending_delete entry of the state file: a .lumen-old name of a release file, nothing else."""
    base = re.sub(r'\.lumen-old(\.\d+)?$', '', str(rel), flags=re.IGNORECASE)
    if base == rel:
        raise UpdateError(f'not an updater .lumen-old file: {rel!r}')
    check_rel(base)


def version_key(v):
    m = re.match(r'^\s*v?(\d+(?:\.\d+)*)', str(v))
    if not m:
        raise UpdateError(f'bad version: {v!r}')
    return tuple(int(x) for x in m.group(1).split('.'))


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


# ---- signature and manifest -------------------------------------------------------------------------------------

def load_pubkey(path=None):
    path = Path(path) if path else HERE / 'update-pubkey.txt'
    text = path.read_text(encoding='ascii').strip() if path.is_file() else ''
    if not text:
        raise UpdateError('updates are not configured: no public key (updater/update-pubkey.txt)')
    try:
        raw = base64.b64decode(text, validate=True)
    except Exception:
        raw = b''
    if len(raw) != 32:
        raise UpdateError('update-pubkey.txt is not a base64 Ed25519 public key')
    return raw


def verify_signature(pub_raw, data, sig_b64):
    try:
        from cryptography.exceptions import InvalidSignature
        from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PublicKey
    except ImportError:
        raise UpdateError('the cryptography module is missing; cannot verify the signature')
    try:
        sig = base64.b64decode(sig_b64.strip(), validate=True)
        Ed25519PublicKey.from_public_bytes(pub_raw).verify(sig, data)
    except (InvalidSignature, ValueError, base64.binascii.Error):
        raise UpdateError('manifest signature is wrong')


def parse_manifest(data, allow_any_archive=False):
    try:
        m = json.loads(data.decode('utf-8'))
    except Exception:
        raise UpdateError('manifest is not valid JSON')
    if not isinstance(m, dict) or m.get('schema') != 1:
        raise UpdateError('unsupported manifest schema')
    for key in ('version', 'archive', 'files'):
        if key not in m:
            raise UpdateError(f'manifest has no "{key}"')
    version_key(m['version'])
    arch = m['archive']
    if not (isinstance(arch, dict) and isinstance(arch.get('url'), str)
            and re.fullmatch(r'[0-9a-f]{64}', str(arch.get('sha256', '')))
            and isinstance(arch.get('size'), int) and 0 < arch['size'] <= MAX_ARCHIVE):
        raise UpdateError('manifest archive entry is wrong')
    if not allow_any_archive and not arch['url'].startswith(ARCHIVE_PREFIX):
        raise UpdateError('archive URL is not a GitHub release of this project')
    if not isinstance(m['files'], list) or not m['files']:
        raise UpdateError('manifest lists no files')
    seen = set()
    for f in m['files']:
        if not isinstance(f, dict):
            raise UpdateError('bad file entry')
        check_rel(f.get('path'))
        if f['path'].lower() in seen:
            raise UpdateError(f'duplicate path {f["path"]}')
        seen.add(f['path'].lower())
        if not (re.fullmatch(r'[0-9a-f]{64}', str(f.get('sha256', ''))) and isinstance(f.get('size'), int)
                and f['size'] >= 0):
            raise UpdateError(f'bad file entry for {f["path"]}')
    prefix = m.get('zip_prefix', '')
    if not isinstance(prefix, str) or '..' in prefix or '\\' in prefix or prefix.startswith('/'):
        raise UpdateError('bad zip_prefix')
    return m


# ---- network ----------------------------------------------------------------------------------------------------

def http_fetch(url, dest=None, limit=MAX_MANIFEST):
    """GET over HTTPS only. Returns the bytes, or writes them to `dest` (a Path) and returns the SHA-256."""
    if not url.startswith('https://'):
        raise UpdateError('only https URLs are allowed')
    req = urllib.request.Request(url, headers={'User-Agent': 'LumenUpdater'})
    h = hashlib.sha256()
    total = 0
    buf = bytearray()
    out = open(dest, 'wb') if dest else None
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            if not r.geturl().startswith('https://'):
                raise UpdateError('redirected to a non-https URL')
            while True:
                chunk = r.read(1 << 20)
                if not chunk:
                    break
                total += len(chunk)
                if total > limit:
                    raise UpdateError('download is larger than allowed')
                h.update(chunk)
                if out:
                    out.write(chunk)
                else:
                    buf += chunk
    except UpdateError:
        raise
    except Exception as e:
        raise UpdateError(f'download failed: {error_text(e)}')
    finally:
        if out:
            out.close()
    return h.hexdigest() if dest else bytes(buf)


# ---- state ------------------------------------------------------------------------------------------------------

class Updater:
    def __init__(self, root, pubkey=None, fetch=None, allow_any_archive=False, manifest_url=DEFAULT_MANIFEST_URL):
        self.root = Path(root).resolve()
        self.pub = pubkey
        self.fetch = fetch or http_fetch
        self.allow_any_archive = allow_any_archive
        self.manifest_url = manifest_url
        self.dir = self.root / UPDATES_DIR
        self.state_path = self.dir / 'update-state.json'
        self.installed_path = self.dir / 'installed-manifest.json'

    # -- helpers
    def _pub(self):
        return self.pub if self.pub is not None else load_pubkey()

    def state(self):
        try:
            return json.loads(self.state_path.read_text(encoding='utf-8'))
        except (OSError, ValueError):
            return {}

    def _write_state(self, **kw):
        self.dir.mkdir(parents=True, exist_ok=True)
        st = self.state()
        st.update(kw)
        st['time'] = time.strftime('%Y-%m-%dT%H:%M:%S')
        tmp = self.state_path.with_suffix('.tmp')
        tmp.write_text(json.dumps(st, indent=2), encoding='utf-8')
        os.replace(tmp, self.state_path)

    def installed_manifest(self):
        try:
            return json.loads(self.installed_path.read_text(encoding='utf-8'))
        except (OSError, ValueError):
            return None

    def current_version(self):
        m = self.installed_manifest()
        if m:
            return m['version']
        v = self.root / 'VERSION'
        return v.read_text(encoding='utf-8').strip() if v.is_file() else '0'

    # -- files that are in use (Windows): rename out of the way, delete later
    def _aside(self, t):
        """Rename t to a free <name>.lumen-old[.N] beside it and remember it for cleanup_old(). Windows lets a running
        exe or a loaded DLL be renamed (not overwritten, not deleted); the renamed file stays in use until its program
        exits. Raises when even the rename is refused (a file opened without delete sharing)."""
        for n in range(100):
            aside = t.with_name(t.name + OLD_SUFFIX + (f'.{n}' if n else ''))
            if not aside.exists():
                break
        else:
            raise UpdateError(f'too many old copies of {t.name}; restart the PC and update again')
        os.rename(t, aside)
        rel = aside.relative_to(self.root).as_posix()
        pending = self.state().get('pending_delete') or []
        if rel not in pending:
            self._write_state(pending_delete=pending + [rel])
        return aside

    def _put(self, src, t):
        """Copy src to t: through t.lumen-new and a rename; a t in use is renamed aside first."""
        t.parent.mkdir(parents=True, exist_ok=True)
        tmp = t.with_name(t.name + NEW_SUFFIX)
        shutil.copyfile(src, tmp)
        try:
            os.replace(tmp, t)
        except PermissionError:
            if not t.exists():
                raise
            self._aside(t)
            os.replace(tmp, t)

    def _remove(self, t):
        """Delete t; a t in use is renamed aside (deleted by a later run)."""
        try:
            t.unlink(missing_ok=True)
        except PermissionError:
            self._aside(t)

    def cleanup_old(self):
        """Delete the .lumen-old files earlier runs renamed aside; those still in use stay on the list."""
        pending = self.state().get('pending_delete') or []
        if not pending:
            return 0
        left = []
        for rel in pending:
            # only the updater's own names, inside the release folder and outside the player's data
            try:
                check_rel_aside(rel)
                (self.root / rel).unlink(missing_ok=True)
            except UpdateError:
                continue
            except OSError:
                left.append(rel)
        self._write_state(pending_delete=left)
        return len(pending) - len(left)

    def fetch_manifest(self):
        data = self.fetch(self.manifest_url)
        sig = self.fetch(self.manifest_url + '.sig')
        verify_signature(self._pub(), data, sig.decode('ascii', 'replace'))
        return data, parse_manifest(data, self.allow_any_archive)

    # -- commands
    def check(self):
        self.recover()
        self.cleanup_old()
        _, m = self.fetch_manifest()
        cur = self.current_version()
        newer = version_key(m['version']) > version_key(cur)
        return {'current': cur, 'latest': m['version'], 'update_available': newer,
                'requires_rebuild': bool(m.get('requires_rebuild')) if newer else False,
                'notes': m.get('notes', '')}

    def apply(self):
        self.recover()
        self.cleanup_old()
        data, m = self.fetch_manifest()
        cur = self.current_version()
        if version_key(m['version']) <= version_key(cur):
            return {'status': 'up-to-date', 'version': cur}
        old = self.installed_manifest()
        stage = self.dir / 'staging'
        shutil.rmtree(stage, ignore_errors=True)
        stage.mkdir(parents=True)
        try:
            self._download_and_stage(m, stage)
            result = self._install(m, data, old, stage, cur)
        finally:
            shutil.rmtree(stage, ignore_errors=True)
        return result

    def _download_and_stage(self, m, stage):
        arch = m['archive']
        zpath = stage / 'release.zip'
        digest = self.fetch(arch['url'], dest=zpath, limit=arch['size'] + 1)
        if digest != arch['sha256'] or zpath.stat().st_size != arch['size']:
            raise UpdateError('downloaded archive does not match the manifest')
        prefix = m.get('zip_prefix', '')
        want = {f['path']: f for f in m['files']}
        files = stage / 'files'
        with zipfile.ZipFile(zpath) as z:
            names = {}
            for info in z.infolist():
                if info.is_dir():
                    continue
                n = info.filename
                if prefix:
                    if not n.startswith(prefix.rstrip('/') + '/'):
                        raise UpdateError(f'archive entry outside {prefix}: {n}')
                    n = n[len(prefix.rstrip('/')) + 1:]
                if n in want:
                    names[n] = info
            missing = set(want) - set(names)
            if missing:
                raise UpdateError(f'archive lacks {len(missing)} manifest files, e.g. {sorted(missing)[0]}')
            for rel, info in names.items():
                check_rel(rel)
                if info.file_size != want[rel]['size']:
                    raise UpdateError(f'size mismatch: {rel}')
                dst = files / rel
                dst.parent.mkdir(parents=True, exist_ok=True)
                with z.open(info) as src, open(dst, 'wb') as out:
                    shutil.copyfileobj(src, out)
                if sha256_file(dst) != want[rel]['sha256']:
                    raise UpdateError(f'hash mismatch: {rel}')
        zpath.unlink()

    def _install(self, m, manifest_bytes, old, stage, cur):
        files = stage / 'files'
        new_paths = {f['path'] for f in m['files']}
        removed = []
        if old:
            removed = [f['path'] for f in old['files'] if f['path'] not in new_paths and not is_protected(f['path'])]
        # only files whose content changes are touched
        todo = []
        for f in m['files']:
            t = self.root / f['path']
            if t.is_file() and sha256_file(t) == f['sha256']:
                continue
            todo.append(f['path'])
        bdir = self.dir / f'backup-{cur}-{time.strftime("%Y%m%d-%H%M%S")}'
        journal = {'from': cur, 'to': m['version'], 'entries': []}
        bdir.mkdir(parents=True)
        for rel in todo + removed:
            t = self.root / rel
            existed = t.is_file()
            if existed:
                b = bdir / 'files' / rel
                b.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(t, b)
            journal['entries'].append({'path': rel, 'existed': existed})
        journal['had_manifest'] = bool(old)
        if old:
            shutil.copy2(self.installed_path, bdir / 'installed-manifest.json')
        (bdir / 'journal.json').write_text(json.dumps(journal, indent=2), encoding='utf-8')
        self._write_state(status='applying', from_version=cur, to_version=m['version'], backup=bdir.name)
        try:
            for rel in todo:
                self._put(files / rel, self.root / rel)
            for rel in removed:
                self._remove(self.root / rel)
            self.dir.mkdir(exist_ok=True)
            self.installed_path.write_bytes(manifest_bytes)
        except Exception as e:
            self._restore(bdir)
            self._write_state(status='rolled-back', error=str(e))
            raise UpdateError(f'update failed, previous version restored: {error_text(e)}')
        self._write_state(status='done', version=m['version'], backup=bdir.name,
                          requires_rebuild=bool(m.get('requires_rebuild')),
                          runtime_abi=m.get('runtime_abi'), shader_cache_schema=m.get('shader_cache_schema'),
                          shader_cache_changed=bool(old and old.get('shader_cache_schema') != m.get('shader_cache_schema')),
                          error=None)
        return {'status': 'updated', 'from': cur, 'to': m['version'], 'changed': len(todo), 'removed': len(removed),
                'requires_rebuild': bool(m.get('requires_rebuild')),
                'shader_cache_changed': self.state()['shader_cache_changed'],
                'in_use': len(self.state().get('pending_delete') or [])}

    def _restore(self, bdir):
        j = json.loads((bdir / 'journal.json').read_text(encoding='utf-8'))
        for e in j['entries']:
            t = self.root / e['path']
            t.with_name(t.name + NEW_SUFFIX).unlink(missing_ok=True)
            if e['existed']:
                b = bdir / 'files' / e['path']
                if not (t.is_file() and sha256_file(t) == sha256_file(b)):
                    self._put(b, t)   # the file now there can be in use too (a rollback run by the new python)
                    shutil.copystat(b, t)
            else:
                self._remove(t)
        # the installed manifest goes back to the one of the old version when the backup holds it
        prev = bdir / 'installed-manifest.json'
        if prev.is_file():
            shutil.copy2(prev, self.installed_path)
        elif not j.get('had_manifest'):
            self.installed_path.unlink(missing_ok=True)

    def recover(self):
        """A run that died while applying leaves status "applying": put the old files back."""
        st = self.state()
        if st.get('status') == 'applying' and st.get('backup'):
            bdir = self.dir / st['backup']
            if (bdir / 'journal.json').is_file():
                self._restore(bdir)
            self._write_state(status='rolled-back', error='an earlier update was interrupted')

    def rollback(self):
        self.recover()
        self.cleanup_old()
        st = self.state()
        if st.get('status') != 'done' or not st.get('backup'):
            raise UpdateError('nothing to roll back')
        bdir = self.dir / st['backup']
        if not (bdir / 'journal.json').is_file():
            raise UpdateError('the backup of the last update is gone')
        self._restore(bdir)
        j = json.loads((bdir / 'journal.json').read_text(encoding='utf-8'))
        self._write_state(status='rolled-back', version=j['from'], error=None)
        return {'status': 'rolled-back', 'version': j['from']}


# ---- running after the launcher ----------------------------------------------------------------------------------

def wait_for_exit(pid, timeout=60.0):
    """Wait until process pid has exited (the launcher that started this run). False when it is still running."""
    if pid <= 0 or pid == os.getpid():
        raise UpdateError('bad --wait-pid')
    if os.name == 'nt':
        import ctypes
        k32 = ctypes.WinDLL('kernel32', use_last_error=True)
        k32.OpenProcess.restype = ctypes.c_void_p
        k32.WaitForSingleObject.argtypes = (ctypes.c_void_p, ctypes.c_uint32)
        k32.CloseHandle.argtypes = (ctypes.c_void_p,)
        h = k32.OpenProcess(0x00100000, False, pid)   # SYNCHRONIZE
        if not h:
            return True   # no such process (or already gone)
        try:
            return k32.WaitForSingleObject(h, int(timeout * 1000)) == 0   # WAIT_OBJECT_0
        finally:
            k32.CloseHandle(h)
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        except PermissionError:
            pass   # exists, owned by someone else
        time.sleep(0.1)
    return False


def relaunch(root):
    """Start the release's own launcher again, detached from this process. Nothing else is ever started."""
    exe = Path(root).resolve() / LAUNCHER
    if not exe.is_file():
        return False
    flags = (subprocess.DETACHED_PROCESS | subprocess.CREATE_NEW_PROCESS_GROUP) if os.name == 'nt' else 0
    subprocess.Popen([str(exe)], cwd=str(exe.parent), close_fds=True, creationflags=flags,
                     stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return True


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--root', required=True, type=Path, help='the release folder (where LumenRecast.exe is)')
    ap.add_argument('--manifest-url', default=DEFAULT_MANIFEST_URL)
    ap.add_argument('--pubkey', type=Path, help='public key file (default: update-pubkey.txt beside this script)')
    ap.add_argument('--wait-pid', type=int, help='apply/rollback: first wait (up to 60 s) for this process to exit; '
                    'the launcher passes its own pid and quits, so LumenRecast.exe is free')
    ap.add_argument('--relaunch', action='store_true',
                    help=f'apply/rollback: start {LAUNCHER} of the release folder again afterwards, also after a failure')
    ap.add_argument('cmd', choices=['check', 'apply', 'rollback', 'status', 'cleanup'])
    a = ap.parse_args(argv)
    res, failed, launcher_gone = None, False, True
    try:
        if a.wait_pid is not None:
            if a.cmd not in ('apply', 'rollback'):
                raise UpdateError('--wait-pid goes with apply or rollback')
            launcher_gone = wait_for_exit(a.wait_pid)
            if not launcher_gone:
                raise UpdateError('the launcher is still running; close it and update again')
        u = Updater(a.root, pubkey=load_pubkey(a.pubkey) if a.cmd in ('check', 'apply') else None,
                    manifest_url=a.manifest_url)
        if a.cmd == 'status':
            res = dict(u.state(), version=u.current_version())
        elif a.cmd == 'cleanup':
            res = {'deleted': u.cleanup_old(), 'in_use': len(u.state().get('pending_delete') or [])}
        else:
            res = getattr(u, a.cmd)()
    except UpdateError as e:
        res, failed = {'error': str(e)}, True
    except OSError as e:
        res, failed = {'error': error_text(e)}, True
    if a.cmd in ('apply', 'rollback'):
        # nobody reads stdout of a run the launcher started and left: the relaunched launcher reads this file
        try:
            d = a.root.resolve() / UPDATES_DIR
            d.mkdir(parents=True, exist_ok=True)
            (d / 'last-run.json').write_text(json.dumps(dict(res, cmd=a.cmd, time=time.strftime('%Y-%m-%dT%H:%M:%S')),
                                                        ensure_ascii=False, indent=2), encoding='utf-8')
        except OSError:
            pass
        if a.relaunch and launcher_gone:
            relaunch(a.root)
    print(json.dumps(res, ensure_ascii=False))
    if failed:
        return 1
    return 10 if res.get('update_available') else 0


if __name__ == '__main__':
    sys.exit(main())
