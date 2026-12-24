#!/usr/bin/env python3
"""Release-side tool for the updater (updater/lumen_updater.py): makes and signs update-manifest.json.

    make_update_manifest.py keygen --private KEY.pem --public updater/update-pubkey.txt
    make_update_manifest.py sign --zip LumenRecast.zip --url <release asset URL> --out-dir DIR
                                 [--key-env LUMEN_UPDATE_SIGNING_KEY | --key KEY.pem] [--version V]
                                 [--requires-rebuild] [--runtime-abi N] [--shader-cache-schema N] [--notes TEXT]
    make_update_manifest.py verify --manifest DIR/update-manifest.json [--pubkey updater/update-pubkey.txt]

keygen is run once by the project owner; the private key never goes into the repository (it belongs in an Actions
secret, see docs/updater.md). sign lists the zip's files (the single top folder of tools/make_release.py --zip is
the manifest's zip_prefix), writes DIR/update-manifest.json and DIR/update-manifest.json.sig (base64 Ed25519 over the
raw manifest bytes), and refuses a zip that holds a protected path. Before writing, sign checks the result the way the
updater will: the signature against the zip's own updater/update-pubkey.txt (a different key stops it; an empty one only
warns, since such a release cannot check its own later updates) and the manifest against the updater's rules.
verify checks a signed manifest against a public key file, as a player's updater would.
"""
import argparse
import base64
import hashlib
import json
import os
import sys
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'updater'))
import lumen_updater as lu  # noqa: E402
from cryptography.hazmat.primitives import serialization  # noqa: E402
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey  # noqa: E402


def keygen(private, public):
    if Path(private).exists():
        sys.exit(f'{private} exists; refusing to overwrite a key')
    k = Ed25519PrivateKey.generate()
    pem = k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())
    Path(private).parent.mkdir(parents=True, exist_ok=True)
    Path(private).write_bytes(pem)
    pub = k.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    Path(public).write_text(base64.b64encode(pub).decode() + '\n', encoding='ascii')
    print(f'private key: {private} (keep it secret, do not commit)\npublic key: {public}')


def load_key(key_file, key_env):
    pem = Path(key_file).read_bytes() if key_file else os.environ.get(key_env, '').encode()
    if not pem:
        sys.exit('no signing key: pass --key FILE or set the environment variable named by --key-env')
    return serialization.load_pem_private_key(pem, None)


def build(zip_path, url, version, prefix_hint=None, **extra):
    zip_path = Path(zip_path)
    with zipfile.ZipFile(zip_path) as z:
        infos = [i for i in z.infolist() if not i.is_dir()]
        tops = {i.filename.split('/')[0] for i in infos}
        prefix = tops.pop() if len(tops) == 1 and all('/' in i.filename for i in infos) else ''
        files = []
        for i in infos:
            rel = i.filename[len(prefix) + 1:] if prefix else i.filename
            lu.check_rel(rel)
            h = hashlib.sha256()
            with z.open(i) as f:
                for c in iter(lambda: f.read(1 << 20), b''):
                    h.update(c)
            files.append({'path': rel, 'size': i.file_size, 'sha256': h.hexdigest()})
    files.sort(key=lambda f: f['path'])
    m = {'schema': 1, 'version': version, 'zip_prefix': prefix,
         'archive': {'url': url, 'size': zip_path.stat().st_size, 'sha256': lu.sha256_file(zip_path)},
         'files': files}
    m.update({k: v for k, v in extra.items() if v not in (None, '', False)})
    return m


def sign(manifest, key):
    data = json.dumps(manifest, indent=1, sort_keys=True, ensure_ascii=False).encode('utf-8')
    return data, base64.b64encode(key.sign(data)).decode() + '\n'


def zip_pubkey(zip_path):
    """The updater/update-pubkey.txt text inside the release zip ('' when it is empty or missing)."""
    with zipfile.ZipFile(zip_path) as z:
        for i in z.infolist():
            parts = i.filename.split('/')
            if parts[-2:] == ['updater', 'update-pubkey.txt'] and len(parts) <= 3:   # at the top or under zip_prefix
                return z.read(i).decode('ascii', 'replace').strip()
    return ''


def public_b64(key):
    raw = key.public_key().public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)
    return base64.b64encode(raw).decode()


def sign_release(zip_path, url, version, key, out_dir, **extra):
    """build + sign + the updater's own checks, then write update-manifest.json and .sig into out_dir.
    Returns the manifest. Used by the sign command and by tools/make_release.py --sign."""
    if not isinstance(key, Ed25519PrivateKey):
        sys.exit('the signing key is not an Ed25519 private key')
    shipped = zip_pubkey(zip_path)
    mine = public_b64(key)
    if shipped and shipped != mine:
        sys.exit(f'{zip_path}: its updater/update-pubkey.txt is {shipped}, the signing key\'s public key is {mine}: '
                 'players of this release would reject every update signed with this key; wrong key or wrong zip')
    if not shipped:
        print(f'warning: {zip_path} ships an empty updater/update-pubkey.txt: this release installs fine, but cannot '
              'check (so will not install) any later update; commit the public key before the next release',
              file=sys.stderr)
    m = build(zip_path, url, version, **extra)
    data, sig = sign(m, key)
    # what a player's updater does with it: a strict parse (release URL of this project) and the signature
    lu.parse_manifest(data)
    lu.verify_signature(base64.b64decode(mine), data, sig)
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / 'update-manifest.json').write_bytes(data)
    (out_dir / 'update-manifest.json.sig').write_text(sig, encoding='ascii')
    return m


def verify(manifest, pubkey=None):
    data = Path(manifest).read_bytes()
    sig = Path(str(manifest) + '.sig').read_text(encoding='ascii')
    lu.verify_signature(lu.load_pubkey(pubkey), data, sig)
    m = lu.parse_manifest(data)
    print(f'{manifest}: signature good, version {m["version"]}, {len(m["files"])} files, archive {m["archive"]["url"]}')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    sp = ap.add_subparsers(dest='cmd', required=True)
    k = sp.add_parser('keygen')
    k.add_argument('--private', required=True)
    k.add_argument('--public', required=True)
    s = sp.add_parser('sign')
    s.add_argument('--zip', required=True)
    s.add_argument('--url', required=True)
    s.add_argument('--out-dir', required=True, type=Path)
    s.add_argument('--version', help='default: the repository VERSION file')
    s.add_argument('--key')
    s.add_argument('--key-env', default='LUMEN_UPDATE_SIGNING_KEY')
    s.add_argument('--requires-rebuild', action='store_true')
    s.add_argument('--runtime-abi', type=int)
    s.add_argument('--shader-cache-schema', type=int)
    s.add_argument('--notes')
    v = sp.add_parser('verify')
    v.add_argument('--manifest', required=True, type=Path)
    v.add_argument('--pubkey', type=Path, help='default: updater/update-pubkey.txt')
    a = ap.parse_args()
    if a.cmd == 'keygen':
        return keygen(a.private, a.public)
    if a.cmd == 'verify':
        try:
            return verify(a.manifest, a.pubkey)
        except lu.UpdateError as e:
            sys.exit(f'{a.manifest}: {e}')
    version = a.version or (Path(__file__).resolve().parent.parent / 'VERSION').read_text().strip()
    try:
        m = sign_release(a.zip, a.url, version, load_key(a.key, a.key_env), a.out_dir,
                         requires_rebuild=a.requires_rebuild, runtime_abi=a.runtime_abi,
                         shader_cache_schema=a.shader_cache_schema, notes=a.notes)
    except lu.UpdateError as e:
        sys.exit(f'the updater would reject this manifest: {e}')
    print(f'{a.out_dir}/update-manifest.json: {len(m["files"])} files, version {version}')


if __name__ == '__main__':
    main()
