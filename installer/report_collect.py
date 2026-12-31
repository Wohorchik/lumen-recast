#!/usr/bin/env python3
"""Build a privacy-checked crash / hang report ZIP from one launcher session folder.

    report_collect.py --session <dir> --root <install dir> --level minimal|standard|extended \
        --out <zip> [--cfg-c runtime/cfg.c] [--list-only] [--prune <reports dir>]

Only an allowlist of files is ever read. Everything else (profile, saves, keys, romfs/exefs,
executables, shader and pipeline caches, mods) is never opened. Text is scrubbed of the user name,
profile and install paths, UNC shares and token-looking strings. A file that still contains the
user name after scrubbing is dropped, and a dump that contains it is dropped rather than edited.

Writes only to --out (through a .part file that is renamed at the end) and, with --prune, deletes
old items inside the given reports folder. Nothing is sent anywhere.
Python 3.12+, standard library only.
"""
from __future__ import annotations

import argparse
import getpass
import hashlib
import json
import os
import re
import shutil
import sys
import struct
import zipfile
from pathlib import Path

COLLECTOR_VERSION = 1
REPORT_SCHEMA_VERSION = 1

LIMITS = {
    'log': 16 * 1024 * 1024,      # log tail after scrubbing
    'dump': 64 * 1024 * 1024,
    'archive': 100 * 1024 * 1024,
    'launcher_log': 1024 * 1024,
}
KEEP_ZIPS = 10
KEEP_SESSIONS = 20
LEVELS = ('minimal', 'standard', 'extended')
REQUIRED = ('status.json', 'report.txt')

TOKEN_RE = re.compile(
    r'(ghp_[A-Za-z0-9]{20,}|sk-[A-Za-z0-9_\-]{20,}|'
    r'(?i:(token|key|secret|password)\s*[=:]\s*)[A-Za-z0-9+/_\-]{16,})'
)
EMAIL_RE = re.compile(r"(?i)[A-Z0-9._%+-]+@[A-Z0-9.-]+\.[A-Z]{2,}")
# Known[] says a key exists, not that its value is safe to share: these hold text the player typed or a name of theirs.
PRIVATE_CONFIG_KEYS = {'SWKBD_ANSWER'}
UNC_RE = re.compile(r'\\\\[^\\\s"]+\\[^\\\s"]+')
DRIVE_USER_RE = re.compile(r'(?i)([A-Z]:[\\/]+Users[\\/]+)[^\\/\s"]+')


class ReportError(Exception):
    pass


def safe_name(name: str) -> bool:
    """Archive names are plain relative names from the allowlist: no traversal, no absolute paths."""
    return bool(name) and not name.startswith(('/', '\\')) and '..' not in Path(name).parts \
        and ':' not in name and '\\' not in name


def check_no_symlink(path: Path) -> None:
    if path.is_symlink():
        raise ReportError(f'symlink refused: {path.name}')


def person_names() -> set[str]:
    """The account's names and the name of its profile folder: Windows keeps the folder when the account is renamed."""
    names = {os.environ.get('USERNAME', ''), os.environ.get('USER', '')}
    names.add(re.split(r'[\\/]', os.environ.get('USERPROFILE', '').rstrip('\\/'))[-1])
    try:
        names.add(getpass.getuser())
    except Exception:
        pass
    return names - {''}


def user_names() -> list[str]:
    """The names long enough to be looked for anywhere; for shorter ones see profile_paths()."""
    return sorted({n for n in person_names() if len(n) >= 3}, key=len, reverse=True)


def profile_paths() -> list[str]:
    r"""\Users\<name> for the names too short to be looked for alone, with either separator and with doubled ones."""
    return [f'{sep}{users}{sep}{variant}' for name in sorted(person_names()) if len(name) < 3
            for variant in sorted({name, name.lower(), name.upper(), name.title()})
            for users in ('Users', 'users', 'USERS') for sep in ('\\', '/', '\\\\')]


def scrub_text(text: str, root: Path, extra: list[str]) -> str:
    """Replace the user name, profile path, install folder, UNC shares and tokens in text."""
    text = EMAIL_RE.sub('<email>', text)   # first: a user name inside an address would break the match
    replacements: list[tuple[str, str]] = []
    for var in ('USERPROFILE', 'LOCALAPPDATA', 'APPDATA', 'TEMP', 'TMP'):
        value = os.environ.get(var)
        if value:
            replacements.append((value, f'<{var.lower()}>'))
    replacements.append((str(root), '<install>'))
    for name in user_names() + extra:
        replacements.append((name, '<user>'))
    for old, new in sorted(replacements, key=lambda r: len(r[0]), reverse=True):
        if not old:
            continue
        for variant in {old, old.replace('\\', '/'), old.replace('/', '\\')}:
            text = re.sub(re.escape(variant), new, text, flags=re.IGNORECASE)
    text = DRIVE_USER_RE.sub(r'\1<user>', text)
    text = UNC_RE.sub(r'<unc>', text)
    text = TOKEN_RE.sub('<token>', text)
    return text


def binary_encodings() -> list[str]:
    """How a name can be stored in a binary dump: UTF-8, UTF-16LE and, on Windows, the ANSI and OEM code pages
    ('mbcs', 'oem'; a Cyrillic name in CP1251 is neither UTF-8 nor UTF-16)."""
    encodings = ['utf-8', 'utf-16-le']
    for codec in ('mbcs', 'oem'):
        try:
            ''.encode(codec)
        except LookupError:   # not on Windows
            continue
        encodings.append(codec)
    return encodings


def contains_user(data: bytes, extra: list[str]) -> bool:
    """True if a user name appears in a binary dump in any encoding of binary_encodings(), as written or in lower,
    upper or title case (Windows paths are case-insensitive), or a short one as a profile folder. Fail closed: a name
    that one code page cannot encode is still searched in the others. The dump is never edited; a hit drops it from
    the report."""
    wanted = profile_paths()
    for name in user_names() + extra:
        wanted += {name, name.lower(), name.upper(), name.title()}
    for text in wanted:
        for codec in binary_encodings():
            try:
                encoded = text.encode(codec)
            except UnicodeEncodeError:
                continue
            if encoded and encoded in data:
                return True
    return False


def read_tail(path: Path, limit: int) -> bytes:
    check_no_symlink(path)
    size = path.stat().st_size
    with path.open('rb') as f:
        if size > limit:
            note = b'[... log cut to last %d bytes ...]\n' % limit
            f.seek(size - limit + len(note))   # the note counts toward the limit quality_check() applies
            return note + f.read()
        return f.read()


def decode(data: bytes) -> str:
    if data.startswith(b'\xff\xfe'):
        return data[2:].decode('utf-16-le', errors='replace')
    if data.startswith(b'\xef\xbb\xbf'):
        data = data[3:]
    return data.decode('utf-8', errors='replace')


def allowed_config_keys(cfg_c: Path | None) -> set[str]:
    """Keys of known[] in runtime/cfg.c. Without the source only the built-in fallback set is used."""
    if cfg_c is None or not cfg_c.is_file():
        return {'FPS_LIMIT', 'FRAME_QUEUE', 'REALTIME', 'DLAA', 'WINDOW_SIZE', 'FULLSCREEN', 'LANGUAGE'}
    text = cfg_c.read_text(encoding='utf-8', errors='replace')
    start = text.index('static const char *const known[]')
    body = text[start:text.index('};', start)]
    return set(re.findall(r'"([A-Z0-9_]+)"', body))


def default_cfg_c() -> Path:
    """The key list when --cfg-c is not given: the copy a release ships beside this script (tools/make_release.py),
    or runtime/cfg.c of a source checkout."""
    here = Path(__file__).resolve().parent
    shipped = here / 'config-keys.txt'
    return shipped if shipped.is_file() else here.parent / 'runtime' / 'cfg.c'


def config_summary(ini: Path, allowed: set[str]) -> dict:
    """Only allowlisted keys; values that look like paths become <path>; everything else is dropped."""
    out: dict[str, str] = {}
    if not ini.is_file():
        return out
    check_no_symlink(ini)
    for raw in decode(ini.read_bytes()).splitlines():
        line = raw.strip()
        if not line or line[0] in '#;[':
            continue
        if '=' not in line:
            continue
        key, value = (s.strip() for s in line.split('=', 1))
        key_up = key.upper()
        if key_up.startswith('LUMEN_') or key_up.startswith('TOTK_'):
            key_up = key_up.split('_', 1)[1]
        if key_up not in allowed:
            continue
        if key_up in PRIVATE_CONFIG_KEYS:
            value = '<redacted>'
        elif key_up.endswith('_DIR') or re.search(r'[:\\/]', value):   # a relative folder has no separator
            value = '<path>'
        out[key_up] = value[:200]
    return dict(sorted(out.items()))


def collect_files(session: Path, root: Path, level: str, cfg_c: Path | None,
                  status: dict) -> dict[str, bytes]:
    """Return {archive name: bytes} for the chosen level, before scrubbing."""
    files: dict[str, bytes] = {}
    logs = root / 'logs'
    for name in REQUIRED:
        p = session / name
        if p.exists():
            check_no_symlink(p)
        if p.is_file():
            files[name] = p.read_bytes()
    system = session / 'system.txt'
    if system.is_file():
        files['system.txt'] = read_tail(system, LIMITS['log'])
    trace = session / 'trace.bin'
    if level != 'minimal' and trace.exists():
        check_no_symlink(trace)
        if trace.is_file():
            files['trace.bin'] = trace.read_bytes()
    if logs.is_dir():
        for name in ('totk.log', 'totk.1.log'):
            p = logs / name
            if p.is_file():
                files[f'logs/{name}'] = read_tail(p, LIMITS['log'])
        started = session.stat().st_ctime
        for p in sorted(logs.glob('play-*.log')):
            if p.is_file() and p.stat().st_mtime >= started - 60:
                files[f'logs/{p.name}'] = read_tail(p, LIMITS['log'])
        launcher = logs / 'launcher.log'
        if launcher.is_file():
            files['logs/launcher.log'] = read_tail(launcher, LIMITS['launcher_log'])
    if level != 'minimal':
        cfg = config_summary(root / 'lumen.ini', allowed_config_keys(cfg_c))
        files['config_summary.json'] = json.dumps(cfg, indent=2, ensure_ascii=False).encode('utf-8')
    if level == 'extended':
        for name in ('crash.dmp', 'hang.dmp'):
            p = session / name
            check_no_symlink(p)
            if p.is_file():
                files[name] = p.read_bytes()
    return files


# Event types of runtime/report.h (RPT_EV_*).
EVENT_NAMES = {1: 'hang_start', 2: 'hang_end', 3: 'crash', 4: 'device_lost', 5: 'restart', 6: 'fatal'}
TRACE_RECORD = struct.Struct('<IHHQIIQ')   # seq, type, tid, ts_ns, code, a0, a1 (runtime/report_ring.h, 32 bytes)


def decode_trace(data: bytes) -> str:
    """trace.bin (the runtime's ring, 512 records) as text in sequence order; unwritten records are skipped."""
    records = []
    for off in range(0, len(data) - TRACE_RECORD.size + 1, TRACE_RECORD.size):
        seq, typ, tid, ts, code, a0, a1 = TRACE_RECORD.unpack_from(data, off)
        if seq:
            records.append((seq, typ, tid, ts, code, a0, a1))
    records.sort()
    if not records:
        return 'no events\n'
    t0 = records[0][3]
    lines = []
    for seq, typ, tid, ts, code, a0, a1 in records:
        name = EVENT_NAMES.get(typ, f'type{typ}')
        lines.append(f'{seq:6d} {(ts - t0) / 1e6:12.3f} ms tid {tid:5d} {name:<12} code {code:#010x} a0 {a0} a1 {a1}')
    return '\n'.join(lines) + '\n'


def make_report_txt(status: dict) -> str:
    keys = ('version', 'build_id', 'game', 'state', 'category', 'code', 'module', 'rva',
            'uptime_ms', 'last_present_ms_ago', 'frames', 'session', 'pid')
    lines = ['Lumen Recast report', '']
    for k in keys:
        if k in status:
            lines.append(f'{k}: {status[k]}')
    return '\n'.join(lines) + '\n'


def quality_check(files: dict[str, bytes], extra: list[str]) -> list[str]:
    """Return a list of problems; an empty list means the report may be packed."""
    problems = []
    for name in REQUIRED:
        if name not in files:
            problems.append(f'missing {name}')
    for name, data in files.items():
        if not safe_name(name):
            problems.append(f'unsafe name {name}')
        if name.endswith(('.dmp', '.bin')):
            if len(data) > LIMITS['dump']:
                problems.append(f'{name} too large')
            if contains_user(data, extra):
                problems.append(f'{name} contains the user name: binary file dropped')
        elif name.startswith('logs/') and len(data) > LIMITS['log']:
            problems.append(f'{name} too large')
        else:
            text = decode(data)
            if contains_user_text(text, extra):
                problems.append(f'{name} still contains the user name after scrubbing')
    return problems


PLACEHOLDER_RE = re.compile(r'<(?:userprofile|localappdata|appdata|temp|tmp|install|user|unc|token|email|redacted)>')


def contains_user_text(text: str, extra: list[str]) -> bool:
    # scrub_text's own words are no hit: with the Windows user name "User" every scrubbed path holds "<user>"
    lowered = PLACEHOLDER_RE.sub('', text).lower()
    return any(n.lower() in lowered for n in user_names() + extra)


def build(session: Path, root: Path, level: str, out: Path, cfg_c: Path | None,
          extra: list[str], list_only: bool) -> dict:
    if level not in LEVELS:
        raise ReportError(f'level must be one of {LEVELS}')
    if not session.is_dir():
        raise ReportError('session folder missing')
    check_no_symlink(session)
    status_path = session / 'status.json'
    if not status_path.is_file():
        raise ReportError('status.json missing')
    status = json.loads(status_path.read_text(encoding='utf-8'))

    raw = collect_files(session, root, level, cfg_c, status)
    files: dict[str, bytes] = {}
    dropped: list[str] = []
    if 'trace.bin' in raw:
        raw['trace.txt'] = decode_trace(raw.pop('trace.bin')).encode('utf-8')
    for name, data in raw.items():
        if name.endswith(('.dmp', '.bin')):
            files[name] = data          # binary: checked and dropped, never edited
        else:
            text = scrub_text(decode(data), root, extra).encode('utf-8')
            if name.startswith('logs/'):   # bytes that are not UTF-8, or scrubbing, can make the tail longer
                text = text[-LIMITS['log']:]
            files[name] = text
    files['report.txt'] = scrub_text(make_report_txt(status), root, extra).encode('utf-8')

    problems = quality_check(files, extra)
    for p in list(problems):
        if p.endswith('binary file dropped'):
            name = p.split(' contains')[0]
            files.pop(name, None)
            dropped.append(name)
    hard = [p for p in problems if not p.endswith('binary file dropped')]
    if hard:
        raise ReportError('; '.join(hard))

    total = sum(len(v) for v in files.values())
    if total > LIMITS['archive']:
        raise ReportError(f'report too large: {total} bytes')

    entries = [{'name': n, 'size': len(d), 'sha256': hashlib.sha256(d).hexdigest()}
               for n, d in sorted(files.items())]
    listing = {'files': entries, 'dropped': dropped, 'total': total}
    if list_only:
        return listing

    manifest = {
        'report_schema_version': REPORT_SCHEMA_VERSION,
        'collector_version': COLLECTOR_VERSION,
        'session': session.name,
        'level': level,
        'category': status.get('category', ''),
        'version': status.get('version', ''),
        'build_id': status.get('build_id', ''),
        'files': entries,
    }
    files['manifest.json'] = json.dumps(manifest, indent=2, ensure_ascii=False).encode('utf-8')

    out.parent.mkdir(parents=True, exist_ok=True)
    free = shutil.disk_usage(out.parent).free
    if free < 2 * total:
        raise ReportError('not enough free space')
    part = out.with_name(out.name + '.part')
    with zipfile.ZipFile(part, 'w', compression=zipfile.ZIP_DEFLATED) as z:
        for name in sorted(files):
            if not safe_name(name):
                raise ReportError(f'unsafe name {name}')
            info = zipfile.ZipInfo(name, date_time=(2020, 1, 1, 0, 0, 0))
            info.compress_type = zipfile.ZIP_DEFLATED
            z.writestr(info, files[name])
    os.replace(part, out)
    listing['zip'] = str(out)
    return listing


def prune(reports: Path) -> None:
    """Keep the newest KEEP_ZIPS archives and KEEP_SESSIONS session folders inside reports/. An old one that cannot be
    deleted (open in another program) is named on stderr and left for the next run."""
    if not reports.is_dir():
        return
    zips = sorted(reports.glob('report-*.zip'), key=lambda p: p.stat().st_mtime, reverse=True)
    for p in zips[KEEP_ZIPS:]:
        try:
            check_no_symlink(p)
            p.unlink()
        except (ReportError, OSError) as e:
            print(f'old report kept: {e}', file=sys.stderr)
    sessions = reports / 'sessions'
    if sessions.is_dir():
        dirs = sorted((d for d in sessions.iterdir() if d.is_dir() and not d.is_symlink()),
                      key=lambda p: p.stat().st_mtime, reverse=True)
        for d in dirs[KEEP_SESSIONS:]:
            try:
                shutil.rmtree(d)
            except OSError as e:
                print(f'old session kept: {e}', file=sys.stderr)


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--session', type=Path, required=True)
    ap.add_argument('--root', type=Path, required=True, help='install folder (holds lumen.ini and logs/)')
    ap.add_argument('--level', choices=LEVELS, default='standard')
    ap.add_argument('--out', type=Path)
    ap.add_argument('--cfg-c', type=Path, default=None, help='runtime/cfg.c, source of the key allowlist')
    ap.add_argument('--extra-name', action='append', default=[],
                    help='extra name to scrub (for example the 8.3 short form of the user folder)')
    ap.add_argument('--list-only', action='store_true')
    ap.add_argument('--prune', type=Path, help='reports folder to tidy after building')
    args = ap.parse_args(argv)
    try:
        if not args.list_only and args.out is None:
            raise ReportError('--out is required unless --list-only')
        result = build(args.session, args.root, args.level, args.out or Path('.'),
                       args.cfg_c or default_cfg_c(), args.extra_name, args.list_only)
    except (ReportError, OSError, json.JSONDecodeError) as e:
        print(json.dumps({'error': str(e)}), file=sys.stderr)
        return 1
    if args.prune:
        try:
            prune(args.prune)
        except OSError as e:   # the report itself is ready
            print(f'old reports not tidied: {e}', file=sys.stderr)
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == '__main__':
    sys.exit(main())
