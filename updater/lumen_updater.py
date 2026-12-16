#!/usr/bin/env python3
"""Lumen Recast updater: replaces the release files from a signed manifest, with a rollback.

Nothing here runs by itself: the launcher (or the player) starts it with a command.
    lumen_updater.py --root <release folder> check
    lumen_updater.py --root <release folder> apply
    lumen_updater.py --root <release folder> rollback
    lumen_updater.py --root <release folder> status
It never touches the player's data (PROTECTED below) and never contacts anything but the release URLs.
Trust comes from an Ed25519 signature over the raw bytes of update-manifest.json (public key: update-pubkey.txt);
without a key file the updater refuses to install anything. Exit codes: 0 done / up to date, 10 an update exists
(check), 1 failure. See docs/updater.md.
"""
import argparse
import base64
import hashlib
import json
import os
import re
import shutil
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

# Player data and the locally built game: never replaced, never deleted, never allowed in a manifest.
PROTECTED_TOP = {'build', 'profile', 'mods', 'logs', 'romfs', 'exefs', 'slots', 'backups', UPDATES_DIR}
PROTECTED_NAMES = {'lumen.ini', 'totk.ini', 'config.local.toml', 'nvngx_dlss.dll'}
PROTECTED_SUFFIX = ('.sav',)


class UpdateError(Exception):
    pass


def is_protected(rel):
    parts = PurePosixPath(rel).parts
    low = [p.lower() for p in parts]
    return (low[0] in PROTECTED_TOP or low[-1] in PROTECTED_NAMES
            or low[-1].endswith(PROTECTED_SUFFIX))


def check_rel(rel):
    if not isinstance(rel, str) or not rel or '\\' in rel or '\0' in rel or ':' in rel:
        raise UpdateError(f'bad path in manifest: {rel!r}')
    p = PurePosixPath(rel)
    if p.is_absolute() or any(x in ('', '.', '..') for x in p.parts) or str(p) != rel:
        raise UpdateError(f'bad path in manifest: {rel!r}')
    if is_protected(rel):
        raise UpdateError(f'manifest touches protected path: {rel}')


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
        raise UpdateError(f'download failed: {e}')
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

    def fetch_manifest(self):
        data = self.fetch(self.manifest_url)
        sig = self.fetch(self.manifest_url + '.sig')
        verify_signature(self._pub(), data, sig.decode('ascii', 'replace'))
        return data, parse_manifest(data, self.allow_any_archive)

    # -- commands
    def check(self):
        self.recover()
        _, m = self.fetch_manifest()
        cur = self.current_version()
        newer = version_key(m['version']) > version_key(cur)
        return {'current': cur, 'latest': m['version'], 'update_available': newer,
                'requires_rebuild': bool(m.get('requires_rebuild')) if newer else False,
                'notes': m.get('notes', '')}

    def apply(self):
        self.recover()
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
                t = self.root / rel
                t.parent.mkdir(parents=True, exist_ok=True)
                tmp = t.with_name(t.name + '.lumen-new')
                shutil.copyfile(files / rel, tmp)
                os.replace(tmp, t)
            for rel in removed:
                (self.root / rel).unlink(missing_ok=True)
            self.dir.mkdir(exist_ok=True)
            self.installed_path.write_bytes(manifest_bytes)
        except Exception as e:
            self._restore(bdir)
            self._write_state(status='rolled-back', error=str(e))
            raise UpdateError(f'update failed, previous version restored: {e}')
        self._write_state(status='done', version=m['version'], backup=bdir.name,
                          requires_rebuild=bool(m.get('requires_rebuild')),
                          runtime_abi=m.get('runtime_abi'), shader_cache_schema=m.get('shader_cache_schema'),
                          shader_cache_changed=bool(old and old.get('shader_cache_schema') != m.get('shader_cache_schema')),
                          error=None)
        return {'status': 'updated', 'from': cur, 'to': m['version'], 'changed': len(todo), 'removed': len(removed),
                'requires_rebuild': bool(m.get('requires_rebuild')),
                'shader_cache_changed': self.state()['shader_cache_changed']}

    def _restore(self, bdir):
        j = json.loads((bdir / 'journal.json').read_text(encoding='utf-8'))
        for e in j['entries']:
            t = self.root / e['path']
            if e['existed']:
                t.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(bdir / 'files' / e['path'], t)
            else:
                t.unlink(missing_ok=True)
            t.with_name(t.name + '.lumen-new').unlink(missing_ok=True)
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


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--root', required=True, type=Path, help='the release folder (where LumenRecast.exe is)')
    ap.add_argument('--manifest-url', default=DEFAULT_MANIFEST_URL)
    ap.add_argument('--pubkey', type=Path, help='public key file (default: update-pubkey.txt beside this script)')
    ap.add_argument('cmd', choices=['check', 'apply', 'rollback', 'status'])
    a = ap.parse_args(argv)
    try:
        u = Updater(a.root, pubkey=load_pubkey(a.pubkey) if a.cmd in ('check', 'apply') else None,
                    manifest_url=a.manifest_url)
        if a.cmd == 'status':
            res = dict(u.state(), version=u.current_version())
        else:
            res = getattr(u, a.cmd)()
    except UpdateError as e:
        print(json.dumps({'error': str(e)}, ensure_ascii=False))
        return 1
    print(json.dumps(res, ensure_ascii=False))
    return 10 if res.get('update_available') else 0


if __name__ == '__main__':
    sys.exit(main())
