#!/usr/bin/env python3
"""Lumen Recast updater: replaces the release files from a signed manifest, with a rollback.

Nothing here runs by itself: the launcher (or the player) starts it with a command.
    lumen_updater.py --root <release folder> check
    lumen_updater.py --root <release folder> download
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
import contextlib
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
sys.path.insert(0, str(HERE))   # the bundled (embeddable) Python does not add a script's own folder
from folder_lock import FolderBusy, FolderLock  # noqa: E402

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

# Names Windows does not store as written: devices (with any extension), a dot or a space at the end, these characters.
WIN_DEVICE = re.compile(r'(con|prn|aux|nul|conin\$|conout\$|(com|lpt)[0-9\u00b9\u00b2\u00b3])\s*(\..*)?', re.IGNORECASE)
WIN_BAD_CHARS = re.compile(r'[\x00-\x1f<>:"|?*\\]')
BACKUP_NAME = re.compile(r'backup-[0-9A-Za-z.+_-]+')


class UpdateError(Exception):
    pass


class UpdateBusy(UpdateError):
    """Another updater or the setup works in this folder: this run changed nothing."""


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
    if not isinstance(rel, str) or not rel or WIN_BAD_CHARS.search(rel):
        raise UpdateError(f'bad path: {rel!r}')
    p = PurePosixPath(rel)
    if p.is_absolute() or any(x in ('', '.', '..') for x in p.parts) or str(p) != rel:
        raise UpdateError(f'bad path: {rel!r}')
    if any(x[-1] in '. ' or WIN_DEVICE.fullmatch(x) for x in p.parts):
        raise UpdateError(f'not a usable Windows file name: {rel!r}')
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


def copy_synced(src, dst):
    """Copy src to dst and have the data on the disk before returning: a rename that follows must not survive a power
    cut that the file's contents did not."""
    with open(src, 'rb') as i, open(dst, 'wb') as o:
        shutil.copyfileobj(i, o, 1 << 20)
        o.flush()
        os.fsync(o.fileno())


def write_synced(path, data):
    with open(path, 'wb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())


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
            expected = r.length   # Content-Length; None when the server does not say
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
            if expected is not None and total < expected:   # read(n) ends without an error when the connection is cut
                raise UpdateError(f'download failed: the connection was cut after {total} of {expected} bytes')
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
        self.download_dir = self.dir / 'download'

    # -- helpers
    def _pub(self):
        return self.pub if self.pub is not None else load_pubkey()

    @contextlib.contextmanager
    def _lock(self):
        try:
            with FolderLock(self.root):
                yield
        except FolderBusy:
            raise UpdateBusy('another update or the game setup is running in this folder; wait until it ends') from None

    def state(self):
        """update-state.json; {} before the first update. An unreadable one (a disk error) reads as status "damaged": what
        the last run left is then unknown, so apply() installs the release again even at the same version."""
        try:
            st = json.loads(self.state_path.read_text(encoding='utf-8'))
        except FileNotFoundError:
            return {}
        except ValueError:
            st = None
        # A state that only lists files still to delete (cleanup_old) carries no status and is not damaged.
        if not isinstance(st, dict) or (st.get('status') not in (
                'done', 'applying', 'rolling-back', 'rolled-back', 'damaged', 'replaced')
                and not (st and set(st) <= {'pending_delete', 'time'})):
            return {'status': 'damaged'}
        if not isinstance(st.get('pending_delete', []), list):
            del st['pending_delete']
        return st

    def _write_state(self, **kw):
        self.dir.mkdir(parents=True, exist_ok=True)
        st = self.state()
        st.update(kw)
        st['time'] = time.strftime('%Y-%m-%dT%H:%M:%S')
        tmp = self.state_path.with_suffix('.tmp')
        write_synced(tmp, json.dumps(st, indent=2).encode('utf-8'))
        os.replace(tmp, self.state_path)

    def installed_manifest(self):
        """The manifest of the installed release, or None. It says which files an update deletes, so it passes the same
        checks as a downloaded one; a damaged one counts as none (nothing is deleted, the version comes from VERSION), and
        so does one that describes another release than the files (see _unpacked_over). After an update cut off between
        VERSION and the manifest the old one still counts: its repair deletes what the new release dropped."""
        m = self._last_manifest()
        if m and self._unpacked_over(m) and not self._half_installed():
            return None
        return m

    def _half_installed(self):
        """Is VERSION from an update that did not finish and cannot be undone?"""
        st = self.state()
        return st.get('status') == 'damaged' and self._version_in(st.get('to_version'))

    def _version_in(self, *versions):
        """Does VERSION hold one of these? False too when it holds no version."""
        try:
            have = version_key((self.root / 'VERSION').read_text(encoding='utf-8'))
            return have in [version_key(v) for v in versions if v]
        except (OSError, UpdateError, ValueError):
            return False

    def _last_manifest(self):
        """The manifest of the last update made here, or None; the files can be another release's by now."""
        try:
            return parse_manifest(self.installed_path.read_bytes(), allow_any_archive=True)
        except (FileNotFoundError, UpdateError):
            return None

    def _unpacked_over(self, m):
        """Was another release unpacked by hand over the one m describes? Then VERSION is not the file m lists. A missing
        VERSION or one that holds no version is damage, not another release."""
        want = next((f['sha256'] for f in m['files'] if f['path'].lower() == 'version'), None)
        v = self.root / 'VERSION'
        if want is None or not v.is_file() or sha256_file(v) == want:
            return False
        try:
            version_key(v.read_text(encoding='utf-8'))
        except (UpdateError, ValueError):
            return False
        return True

    def current_version(self):
        m = self.installed_manifest()
        if m:
            return m['version']
        v = self.root / 'VERSION'
        if not v.is_file():
            return '0'
        try:
            value = v.read_text(encoding='utf-8').strip()
            version_key(value)
        except (ValueError, UpdateError):
            # A damaged install takes the latest release, whatever is left of its VERSION.
            if self.state().get('status') != 'damaged':
                raise UpdateError('bad version in VERSION') from None
            return '0'
        return value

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
        copy_synced(src, tmp)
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

    def cleanup_backups(self):
        """Delete the backups of earlier updates: rollback() only ever uses the one the state names, so the others just take
        disk space (each holds every file its update replaced). The named one stays, and with any doubt about it all do.
        Called under the lock, after an update is done."""
        st = self.state()
        if st.get('status') != 'done':
            return 0
        try:
            keep, _ = self._backup(st)
        except UpdateError:
            return 0
        deleted = 0
        for p in list(self.dir.iterdir()):
            if p.name.lower() == keep.name.lower() or not BACKUP_NAME.fullmatch(p.name):
                continue
            try:
                shutil.rmtree(p)   # refuses a link or a junction instead of following it
                deleted += 1
            except OSError:
                pass   # a file in it is open: the next update tries again
        return deleted

    # -- commands
    def _wanted(self, m, cur):
        """Is m to be installed over version cur? After a damaged update also the same version: it puts the files right."""
        new, old = version_key(m['version']), version_key(cur)
        return new > old or (new == old and self.state().get('status') == 'damaged')

    def check(self):
        with self._lock():
            self.recover()
            self.cleanup_old()
        _, m = self.fetch_manifest()
        cur = self.current_version()
        newer = self._wanted(m, cur)
        return {'current': cur, 'latest': m['version'], 'update_available': newer,
                'requires_rebuild': bool(m.get('requires_rebuild')) if newer else False,
                'size': m['archive']['size'], 'notes': m.get('notes', '')}

    def download(self):
        """Fetch the release zip ahead of apply(), so the launcher can stay open, show the progress (the size of
        updates/download/release.part) and report a failure; apply() then only has to unpack and replace."""
        with self._lock():
            self.recover()
            self.cleanup_old()
            _, m = self.fetch_manifest()
            cur = self.current_version()
            shutil.rmtree(self.download_dir, ignore_errors=True)
            if not self._wanted(m, cur):
                return {'status': 'up-to-date', 'version': cur}
            todo, removed = self._changes(m, self.installed_manifest())
            staged = sum(f['size'] for f in m['files'])
            self._check_space(m, todo, removed, staged, m['archive']['size'])
            self.download_dir.mkdir(parents=True)
            part = self.download_dir / 'release.part'
            try:
                self._fetch_archive(m, part)
                os.replace(part, self.download_dir / 'release.zip')
            except BaseException:
                shutil.rmtree(self.download_dir, ignore_errors=True)
                raise
        return {'status': 'downloaded', 'version': m['version']}

    def apply(self):
        with self._lock():
            return self._apply()

    def _apply(self):
        self.recover()
        self.cleanup_old()
        data, m = self.fetch_manifest()
        cur = self.current_version()
        if not self._wanted(m, cur):
            return {'status': 'up-to-date', 'version': cur}
        old = self.installed_manifest()
        stage = self.dir / 'staging'
        shutil.rmtree(stage, ignore_errors=True)
        stage.mkdir(parents=True, exist_ok=True)
        try:
            self._download_and_stage(m, stage)
            result = self._install(m, data, old, stage, cur)
        finally:
            shutil.rmtree(stage, ignore_errors=True)
            shutil.rmtree(self.download_dir, ignore_errors=True)
        return result

    def _fetch_archive(self, m, dest):
        arch = m['archive']
        digest = self.fetch(arch['url'], dest=dest, limit=arch['size'] + 1)
        if digest != arch['sha256'] or dest.stat().st_size != arch['size']:
            raise UpdateError('downloaded archive does not match the manifest')

    def _download_and_stage(self, m, stage):
        zpath = stage / 'release.zip'
        ready = self.download_dir / 'release.zip'   # from download(); trusted no more than a fresh one
        if ready.is_file() and ready.stat().st_size == m['archive']['size'] and sha256_file(ready) == m['archive']['sha256']:
            os.replace(ready, zpath)
        else:
            self._fetch_archive(m, zpath)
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

    def _changes(self, m, old):
        """(files to write, files to delete) to get from the installed release to m."""
        # Windows names do not differ by case: bin/a.dll of the old release is the file Bin/a.dll of the new one, and
        # deleting it would delete the file just installed
        new_paths = {f['path'].lower() for f in m['files']}
        removed = []
        if old:
            removed = [f['path'] for f in old['files']
                       if f['path'].lower() not in new_paths and not is_protected(f['path'])]
        # only files whose content changes are touched
        todo = []
        for f in m['files']:
            t = self.root / f['path']
            if t.is_file() and sha256_file(t) == f['sha256']:
                continue
            todo.append(f['path'])
        return todo, removed

    def _install(self, m, manifest_bytes, old, stage, cur):
        files = stage / 'files'
        todo, removed = self._changes(m, old)
        self._check_space(m, todo, removed)
        bdir = self.dir / f'backup-{re.sub(r"[^0-9A-Za-z.+_-]", "_", cur)}-{time.strftime("%Y%m%d-%H%M%S")}'
        for n in range(1, 100):   # two updates in one second
            if not bdir.exists():
                break
            bdir = bdir.with_name(re.sub(r'(-\d{8}-\d{6}).*$', rf'\1-{n}', bdir.name))
        journal = {'from': cur, 'to': m['version'], 'entries': []}
        st = self.state()
        repair = st.get('status') == 'damaged'
        if repair:   # the backup will hold damaged files, VERSION maybe that of the update which was cut: see _undone()
            journal.update(damaged=True, damaged_version=st.get('to_version'))
        bdir.mkdir(parents=True)
        try:
            for rel in todo + removed:
                t = self.root / rel
                existed = t.is_file()
                if existed:
                    b = bdir / 'files' / rel
                    b.parent.mkdir(parents=True, exist_ok=True)
                    copy_synced(t, b)
                    shutil.copystat(t, b)
                entry = {'path': rel, 'existed': existed}
                if existed:
                    entry['sha256'] = sha256_file(t)
                    if sha256_file(b) != entry['sha256']:
                        raise UpdateError('backup verification failed')
                journal['entries'].append(entry)
            journal['had_manifest'] = bool(old)
            if old:
                copy_synced(self.installed_path, bdir / 'installed-manifest.json')
                journal['manifest_sha256'] = sha256_file(self.installed_path)
                if sha256_file(bdir / 'installed-manifest.json') != journal['manifest_sha256']:
                    raise UpdateError('backup verification failed')
            write_synced(bdir / 'journal.json', json.dumps(journal, indent=2).encode('utf-8'))
        except Exception:
            shutil.rmtree(bdir, ignore_errors=True)   # nothing is replaced yet: half a backup is of no use
            raise
        self._write_state(status='applying', from_version=cur, to_version=m['version'], backup=bdir.name,
                          journal_backup=bdir.name, journal_sha256=sha256_file(bdir / 'journal.json'))
        try:
            for rel in todo:
                self._put(files / rel, self.root / rel)
            for rel in removed:
                self._remove(self.root / rel)
            self.dir.mkdir(exist_ok=True)
            write_synced(self.installed_path, manifest_bytes)
        except Exception as e:
            self._restore(bdir, journal)
            self._undone(journal, error=str(e))
            shutil.rmtree(bdir, ignore_errors=True)   # every old file is back in its place
            raise UpdateError(f'update failed, previous version restored: {error_text(e)}')
        # from == to: there is nothing to go back to after a repair (launcher-lumen/update_result.hpp read_state)
        self._write_state(status='done', version=m['version'], backup=bdir.name, from_version=m['version'] if repair else cur,
                          requires_rebuild=bool(m.get('requires_rebuild')),
                          runtime_abi=m.get('runtime_abi'), shader_cache_schema=m.get('shader_cache_schema'),
                          shader_cache_changed=bool(old and old.get('shader_cache_schema') != m.get('shader_cache_schema')),
                          error=None)
        if version_key(m['version']) != version_key(cur):   # a repair of the same version backed up damaged files
            self.cleanup_backups()
        return {'status': 'updated', 'from': cur, 'to': m['version'], 'changed': len(todo), 'removed': len(removed),
                'requires_rebuild': bool(m.get('requires_rebuild')),
                'shader_cache_changed': self.state()['shader_cache_changed'],
                'in_use': len(self.state().get('pending_delete') or [])}

    def _check_space(self, m, todo, removed, staged=0, archive=0):
        """Refuse before anything changes when the disk cannot hold the backup, the new files and one temporary copy
        (which putting the old files back needs too). Before the download also the unpacked files (staged) and, while
        they are unpacked, the archive."""
        def size(p):
            return p.stat().st_size if p.is_file() else 0
        new_size = {f['path']: f['size'] for f in m['files']}
        backup = grow = biggest = 0
        for rel in todo:
            new, old = new_size[rel], size(self.root / rel)
            backup, grow, biggest = backup + old, grow + max(0, new - old), max(biggest, new, old)
        backup += sum(size(self.root / rel) for rel in removed)
        if shutil.disk_usage(self.dir).free < staged + max(archive, backup + grow + biggest):
            raise UpdateError(NO_SPACE)

    def _backup(self, st):
        """(folder, journal) of the backup the state names. The journal decides which files are replaced and deleted, so
        every path in it is checked, and every backed up file must be there, before anything is touched."""
        name = st.get('backup')
        if not isinstance(name, str) or not BACKUP_NAME.fullmatch(name):
            raise UpdateError('the state file names no backup')
        bdir = self.dir / name
        try:
            raw = (bdir / 'journal.json').read_bytes()
            if st.get('journal_backup') == name and hashlib.sha256(raw).hexdigest() != st.get('journal_sha256'):
                raise UpdateError('the journal of the last update is damaged')
            j = json.loads(raw.decode('utf-8'))
        except (FileNotFoundError, NotADirectoryError):
            raise UpdateError('the backup of the last update is gone') from None
        except ValueError:
            j = None
        if not isinstance(j, dict) or not isinstance(j.get('entries'), list) or not isinstance(j.get('from'), str):
            raise UpdateError('the journal of the last update is damaged')
        # Journals of v0.4.0 carry no "damaged" flag. It installed the version it found only to repair it.
        if j.get('to') and not j.get('damaged'):
            try:
                if version_key(j['from']) == version_key(j['to']):
                    j.update(damaged=True, damaged_version=j['to'])
            except UpdateError:
                raise UpdateError('the journal of the last update is damaged') from None
        for e in j['entries']:
            if not isinstance(e, dict) or not isinstance(e.get('existed'), bool):
                raise UpdateError('the journal of the last update is damaged')
            try:
                check_rel(e.get('path'))
            except UpdateError as err:
                raise UpdateError(f'the journal of the last update is damaged: {err}') from None
            if e['existed'] and not (bdir / 'files' / e['path']).is_file():
                raise UpdateError(f'the backup of the last update lacks {e["path"]}')
            if e['existed'] and 'sha256' in e and sha256_file(bdir / 'files' / e['path']) != e['sha256']:
                raise UpdateError('damaged backup file')
        if 'manifest_sha256' in j:
            prev = bdir / 'installed-manifest.json'
            if not prev.is_file() or sha256_file(prev) != j['manifest_sha256']:
                raise UpdateError('damaged backup manifest')
        return bdir, j

    def _restore(self, bdir, j):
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
            copy_synced(prev, self.installed_path)
        elif not j.get('had_manifest'):
            self.installed_path.unlink(missing_ok=True)

    def _undone(self, j, **kw):
        """The state once the files of the backup j describes are back: "rolled-back", or "damaged" when the update it
        belongs to was the repair of a damaged install. Those files are the damaged ones, still to be repaired."""
        if j.get('damaged'):
            kw.update(status='damaged', to_version=j.get('damaged_version'))
        self._write_state(**{'status': 'rolled-back', **kw})
        self._put_back = True

    def _other_release(self, j):
        """Is VERSION from none of the releases that the interrupted run j found or brought?"""
        try:
            version_key((self.root / 'VERSION').read_text(encoding='utf-8'))
        except (OSError, UpdateError, ValueError):
            return False
        return not self._version_in(j['from'], j.get('to'), j.get('damaged_version'))

    def recover(self):
        """A run that died half way leaves status "applying" or "rolling-back": put (the rest of) the old files back.
        Without a usable backup the status becomes "damaged" (see state()). A release unpacked by hand meanwhile stays
        (status "replaced"): the backup holds only some files. Returns the status it found."""
        st = self.state()
        found = st.get('status')
        self._put_back = False
        if found in ('applying', 'rolling-back'):
            try:
                bdir, j = self._backup(st)
            except UpdateError as e:
                self._write_state(status='damaged', error=f'an earlier update was interrupted and cannot be undone: {e}')
                return found
            if self._other_release(j):
                for e in j['entries']:
                    t = self.root / e['path']
                    t.with_name(t.name + NEW_SUFFIX).unlink(missing_ok=True)
                self._write_state(status='replaced', error=None)
                shutil.rmtree(bdir, ignore_errors=True)
                return found
            self._restore(bdir, j)
            if found == 'applying':
                self._undone(j, error='an earlier update was interrupted')
                shutil.rmtree(bdir, ignore_errors=True)   # every old file is back in its place
            else:
                self._undone(j, version=j['from'], error=None)
        return found

    def rollback(self):
        with self._lock():
            return self._rollback()

    def _rollback(self):
        self.recover()
        self.cleanup_old()
        st = self.state()
        if self._put_back:   # recover() has just done it
            return {'status': 'rolled-back', 'version': self.current_version()}
        if st.get('status') != 'done':
            raise UpdateError('nothing to roll back')
        m = self._last_manifest()
        if m and self._unpacked_over(m):   # the backup holds only some files: putting them back would mix two releases
            raise UpdateError(f'nothing to roll back: version {self.current_version()} was unpacked by hand over the last '
                              f'update ({m["version"]})')
        bdir, j = self._backup(st)
        if j.get('damaged'):
            raise UpdateError('nothing to roll back: the last update repaired a damaged install')
        self._write_state(status='rolling-back')
        self._restore(bdir, j)
        self._undone(j, version=j['from'], error=None)
        return {'status': 'rolled-back', 'version': j['from']}

    def cleanup(self):
        with self._lock():
            return {'deleted': self.cleanup_old(), 'in_use': len(self.state().get('pending_delete') or [])}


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
    ap.add_argument('cmd', choices=['check', 'download', 'apply', 'rollback', 'status', 'cleanup'])
    a = ap.parse_args(argv)
    res, failed, launcher_gone = None, False, True
    try:
        if a.wait_pid is not None:
            if a.cmd not in ('apply', 'rollback'):
                raise UpdateError('--wait-pid goes with apply or rollback')
            launcher_gone = wait_for_exit(a.wait_pid)
            if not launcher_gone:
                raise UpdateError('the launcher is still running; close it and update again')
        u = Updater(a.root, pubkey=load_pubkey(a.pubkey) if a.cmd in ('check', 'download', 'apply') else None,
                    manifest_url=a.manifest_url)
        if a.cmd == 'status':
            res = dict(u.state(), version=u.current_version())
        else:
            res = getattr(u, a.cmd)()
    except UpdateBusy as e:
        res, failed = {'error': str(e)}, True
        if not (a.relaunch and launcher_gone):
            # nothing to report to a launcher: last-run.json is left to the run that holds the folder
            print(json.dumps(res, ensure_ascii=False))
            return 1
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
