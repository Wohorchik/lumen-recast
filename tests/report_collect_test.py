"""report_collect: a synthetic session folder becomes a ZIP that holds only allowlisted files, with the user
name, profile, install and UNC paths and tokens scrubbed; binary files that contain the user name are dropped,
unsafe names and symlinks are refused, the ZIP is written through a .part file, and old reports are pruned.
No game files, no Windows needed. Run: python tests/report_collect_test.py"""
import hashlib
import json
import os
import sys
import tempfile
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'installer'))
import report_collect as rc  # noqa: E402

USER = 'TestUser'
real_user_names = rc.user_names
rc.user_names = lambda: [USER]          # fixed for the test; the real collector reads the environment


def write(path: Path, data, mode='w'):
    path.parent.mkdir(parents=True, exist_ok=True)
    if isinstance(data, bytes):
        path.write_bytes(data)
    else:
        path.write_text(data, encoding='utf-8')


def make_install(base: Path) -> tuple[Path, Path]:
    root = base / 'Lumen'
    session = root / 'reports' / 'sessions' / 'sess1'
    write(session / 'status.json', json.dumps({
        'schema': 1, 'session': 'sess1', 'pid': 1234, 'version': 'v0.3.13+abc', 'game': 202,
        'build_id': 'B1F12FD919EAE86A', 'state': 'crash', 'category': 'ACCESS_VIOLATION',
        'code': '0xc0000005', 'module': 'lumen.exe', 'rva': '0x1234', 'uptime_ms': 5000,
        'frames': 300}))
    write(session / 'system.txt', 'OS C:\\Users\\TestUser\\AppData\\x\n\\\\srv\\share\\dir\nCPU ok\n')
    write(session / 'trace.bin', b'\x00\x01 event data without user')
    write(session / 'crash.dmp', b'MDMP' + b'\x00' * 100)
    write(root / 'lumen.ini', '[display]\nfps_limit = 60\nsecret_thing = 5\n'
          'mod_dir = C:\\Games\\mods\nwindow_size = 1280x720\n')
    write(root / 'logs' / 'totk.log',
          'start C:\\Users\\TestUser\\Lumen\nkey ghp_abcdefghijklmnopqrstuvwxyz123456\n'
          'token=ABCDEFGHIJKLMNOPQRSTUV123456\n')
    write(root / 'logs' / 'totk.1.log', 'C:/Users/TestUser/x\n')
    write(root / 'logs' / 'play-1.log', 'play ok\n')
    write(root / 'logs' / 'launcher.log', 'launch\n')
    # never allowed
    write(root / 'profile' / 'save.bin', b'SAVE')
    write(root / 'keys' / 'prod.keys', 'key')
    write(root / 'exefs' / 'main', b'EXE')
    write(root / 'mods' / 'x.arc', b'MOD')
    write(root / 'shader-cache' / 'pipeline-keys.bin', b'CACHE')
    write(root / 'lumen.exe', b'MZ')
    return root, session


def zip_names(path: Path) -> list[str]:
    with zipfile.ZipFile(path) as z:
        return sorted(z.namelist())


def zip_text(path: Path) -> str:
    out = []
    with zipfile.ZipFile(path) as z:
        for n in z.namelist():
            out.append(z.read(n).decode('utf-8', errors='replace'))
    return '\n'.join(out)


def test_allowlist_and_scrub(base: Path):
    root, session = make_install(base)
    out = base / 'out' / 'r1.zip'
    res = rc.build(session, root, 'extended', out, None, [], False)
    names = zip_names(out)
    for forbidden in ('profile', 'keys', 'exefs', 'mods', 'shader', 'lumen.exe', 'save', 'prod'):
        assert not any(forbidden in n for n in names), (forbidden, names)
    for needed in ('status.json', 'report.txt', 'system.txt', 'trace.txt', 'config_summary.json',
                   'logs/totk.log', 'logs/launcher.log', 'logs/play-1.log', 'crash.dmp', 'manifest.json'):
        assert needed in names, (needed, names)
    text = zip_text(out)
    assert USER not in text, 'user name leaked'
    assert 'ghp_' not in text and 'ABCDEFGHIJKLMNOP' not in text, 'token leaked'
    assert '\\\\srv\\share' not in text and '<unc>' in text
    assert '<install>' in text or '<user>' in text
    assert res['files'] and not res['dropped']
    with zipfile.ZipFile(out) as z:
        man = json.loads(z.read('manifest.json'))
        for entry in man['files']:
            data = z.read(entry['name'])
            assert hashlib.sha256(data).hexdigest() == entry['sha256'], entry['name']
    assert not (base / 'out' / 'r1.zip.part').exists()
    print('allowlist and scrub ok')


def test_config_summary(base: Path):
    root, session = make_install(base)
    cfg = base / 'cfg.c'
    write(cfg, 'static const char *const known[] = {\n  "FPS_LIMIT",\n  "WINDOW_SIZE",\n};\n')
    allowed = rc.allowed_config_keys(cfg)
    assert allowed == {'FPS_LIMIT', 'WINDOW_SIZE'}, allowed
    summary = rc.config_summary(root / 'lumen.ini', allowed)
    assert summary == {'FPS_LIMIT': '60', 'WINDOW_SIZE': '1280x720'}, summary
    summary2 = rc.config_summary(root / 'lumen.ini', {'MOD_DIR'})
    assert summary2 == {'MOD_DIR': '<path>'}, summary2
    keys = rc.allowed_config_keys(rc.default_cfg_c())   # without --cfg-c: every key of runtime/cfg.c, not a few
    assert {'FPS_LIMIT', 'BIND_A', 'ASPECT'} <= keys and len(keys) > 100, len(keys)
    print('config summary ok')


def test_private_values(base: Path):
    root, session = make_install(base)
    with (root / 'lumen.ini').open('a', encoding='utf-8') as f:
        f.write('mods_order = contact@example.invalid|some-mod\n'
                'profile_dir = private-profile\n'
                'swkbd_answer = private-answer\n')
    out = base / 'privacy.zip'
    rc.build(session, root, 'standard', out, rc.default_cfg_c(), [], False)
    text = zip_text(out)
    for secret in ('contact@example.invalid', 'private-profile', 'private-answer'):
        assert secret not in text, secret
    assert 'some-mod' in text and 'FPS_LIMIT' in text   # which mods are on is what a report is read for
    print('private values ok')


def test_binary_with_user_is_dropped(base: Path):
    root, session = make_install(base)
    write(session / 'crash.dmp', 'hello TestUser'.encode('utf-16-le'))
    out = base / 'out' / 'r2.zip'
    res = rc.build(session, root, 'extended', out, None, [], False)
    assert 'crash.dmp' in res['dropped'], res
    assert 'crash.dmp' not in zip_names(out)
    print('binary with user name dropped ok')


def test_binary_encodings(base: Path):
    """A dump that holds the user name only in a Windows code page, or in another case, is dropped; a clean dump
    is kept and listed in the manifest. On Windows 'mbcs' must be among the encodings."""
    if os.name == 'nt':
        assert 'mbcs' in rc.binary_encodings(), rc.binary_encodings()
    saved = rc.user_names
    try:
        for i, (name, data) in enumerate([
                (USER, b'MDMP' + b'\x00' * 8 + USER.upper().encode('utf-16-le')),
                (USER, b'MDMP' + b'\x00' * 8 + USER.lower().encode('utf-8')),
                ('Сергей', b'MDMP' + b'\x00' * 8 + 'Сергей'.encode('utf-16-le')),
                ('Сергей', b'MDMP' + b'\x00' * 8 + 'СЕРГЕЙ'.encode('utf-8'))]):
            rc.user_names = lambda n=name: [n]
            root, session = make_install(base / f'v{i}')
            write(session / 'crash.dmp', data)
            out = base / 'out' / f'enc{i}.zip'
            res = rc.build(session, root, 'extended', out, None, [], False)
            assert 'crash.dmp' in res['dropped'], (name, res)
            assert 'crash.dmp' not in zip_names(out)
            with zipfile.ZipFile(out) as z:
                assert 'crash.dmp' not in z.read('manifest.json').decode('utf-8')
        if 'mbcs' in rc.binary_encodings():
            import locale
            name = encoded = None
            for candidate in ('Сергей', 'Andrés'):   # whichever the runner's ANSI code page can hold
                try:
                    name, encoded = candidate, candidate.encode('mbcs')
                    break
                except UnicodeEncodeError:
                    continue
            assert encoded and encoded != name.encode('utf-8'), (name, encoded)
            rc.user_names = lambda: [name]
            root, session = make_install(base / 'mbcs')
            write(session / 'crash.dmp', b'MDMP' + b'\x00' * 8 + encoded)
            res = rc.build(session, root, 'extended', base / 'out' / 'mbcs.zip', None, [], False)
            assert 'crash.dmp' in res['dropped'], (locale.getpreferredencoding(False), res)
            print(f'ANSI code page dump dropped ok ({locale.getpreferredencoding(False)})')
        rc.user_names = lambda: [USER]
        root, session = make_install(base / 'clean')
        write(session / 'crash.dmp', b'MDMP' + b'\x00' * 100)
        out = base / 'out' / 'clean.zip'
        res = rc.build(session, root, 'extended', out, None, [], False)
        assert 'crash.dmp' in zip_names(out) and 'crash.dmp' not in res['dropped'], res
        with zipfile.ZipFile(out) as z:
            assert 'crash.dmp' in z.read('manifest.json').decode('utf-8')
    finally:
        rc.user_names = saved
    print('binary encodings ok')


def test_profile_folder_in_dump(base: Path):
    """The profile folder keeps its name when the account is renamed, and a name of one or two letters is looked for
    as a folder under Users only: either drops the dump; a dump that merely holds those letters stays."""
    cases = [('vanya', r'C:\Users\ivanpetrov', r'D:\x C:\Users\IVANPETROV\Games', True),
             ('vanya', 'C:\\Users\\ivanpetrov\\', 'name ivanpetrov', True),
             ('Ян', r'C:\Users\Ян', r'C:\Users\Ян\Games', True),
             ('Ян', r'C:\Users\Ян', r'c:\users\ян\games', True),
             ('Ян', r'C:\Users\Ян', 'C:/Users/Ян/Games', True),
             ('Ян', r'C:\Users\Ян', r'{"dir": "C:\\Users\\Ян\\Games"}', True),
             ('longname', r'C:\Users\jo', r'C:\Users\jo\Games', True),
             ('Ян', r'C:\Users\Ян', 'Январь', False),
             ('Ян', r'C:\Users\Ян', r'C:\Users\Public', False)]
    with mock.patch.object(rc, 'user_names', real_user_names):
        for i, (account, profile, text, dropped) in enumerate(cases):
            env = dict.fromkeys(('USERNAME', 'USER', 'LOGNAME', 'LNAME'), account)
            with mock.patch.dict(os.environ, env, USERPROFILE=profile):
                for codec in ('utf-8', 'utf-16-le'):
                    root, session = make_install(base / f'{i}-{codec}')
                    write(session / 'crash.dmp', b'MDMP' + b'\x00' * 8 + text.encode(codec))
                    out = base / 'out' / f'{i}-{codec}.zip'
                    res = rc.build(session, root, 'extended', out, None, [], False)
                    assert ('crash.dmp' in res['dropped']) == dropped, (account, profile, text, codec, res['dropped'])
                    assert ('crash.dmp' in zip_names(out)) != dropped
    print('profile folder in a dump ok')


def test_trace_decoding(base: Path):
    import struct
    rec = struct.Struct('<IHHQIIQ')
    data = bytearray(512 * 32)
    # seq 2 is stored before seq 1 (slot order), and one slot is never written (seq 0)
    data[0:32] = rec.pack(2, 2, 3, 5_000_000, 0, 7, 9)
    data[32:64] = rec.pack(1, 1, 3, 1_000_000, 0, 0, 0)
    text = rc.decode_trace(bytes(data))
    lines = text.strip().splitlines()
    assert len(lines) == 2, lines
    assert lines[0].split()[0] == '1' and 'hang_start' in lines[0]
    assert 'hang_end' in lines[1] and '4.000 ms' in lines[1]
    assert rc.decode_trace(bytes(512 * 32)) == 'no events\n'
    root, session = make_install(base)
    write(session / 'trace.bin', bytes(data))
    out = base / 'out' / 'r6.zip'
    rc.build(session, root, 'standard', out, None, [], False)
    names = zip_names(out)
    assert 'trace.txt' in names and 'trace.bin' not in names, names
    print('trace decoding ok')


def test_utf16_log_scrub(base: Path):
    root, session = make_install(base)
    write(root / 'logs' / 'totk.log', b'\xff\xfe' + 'open C:\\Users\\TestUser\\doc\n'.encode('utf-16-le'))
    out = base / 'out' / 'r3.zip'
    rc.build(session, root, 'standard', out, None, [], False)
    assert USER not in zip_text(out)
    print('utf-16 log scrub ok')


def test_user_name_that_is_a_placeholder_word(base: Path):
    """The Windows user name "User" (or "Temp"): the scrubbed text holds <user>, <userprofile>, <temp>; the report is
    still made, and a name left in the text is still found."""
    root, session = make_install(base)
    names = rc.user_names
    for name in ('User', 'Temp', 'install'):
        write(root / 'logs' / 'totk.log', f'start C:\\Users\\{name}\\Lumen\n')
        write(session / 'system.txt', f'OS C:\\Users\\{name}\\x\n')
        rc.user_names = lambda: [name]
        try:
            out = base / f'{name}.zip'
            rc.build(session, root, 'standard', out, None, [], False)
            assert f'\\{name}\\' not in zip_text(out)
            assert rc.contains_user_text(f'<user> {name}', [])
        finally:
            rc.user_names = names
    print('user name that is a placeholder word ok')


def test_refusals(base: Path):
    assert not rc.safe_name('../x') and not rc.safe_name('/abs') and not rc.safe_name('a\\b')
    assert not rc.safe_name('C:x') and rc.safe_name('logs/totk.log')
    root, session = make_install(base)
    target = base / 'secret.txt'
    write(target, 'x')
    link = session / 'trace.bin'
    link.unlink()
    try:
        os.symlink(target, link)
    except OSError:
        link = None   # Windows without the symlink privilege: this refusal cannot be set up here
        print('symlink refusal skipped (no privilege)')
    if link is not None:
        try:
            rc.build(session, root, 'standard', base / 'out' / 'r4.zip', None, [], False)
        except rc.ReportError as e:
            assert 'symlink' in str(e) or 'trace' in str(e) or 'refused' in str(e), e
        else:
            raise AssertionError('symlink accepted')
    print('refusals ok')


def test_linked_dump_refused(base: Path):
    """crash.dmp or hang.dmp that is a link to some other file: its contents never reach the report."""
    for name in ('crash.dmp', 'hang.dmp'):
        root, session = make_install(base / name)
        secret = base / f'{name}.secret'
        write(secret, b'SECRET')
        (session / name).unlink(missing_ok=True)
        try:
            (session / name).symlink_to(secret)
        except OSError:
            print('linked dump: skipped (no right to make a link)')
            return
        out = base / f'{name}.zip'
        try:
            rc.build(session, root, 'extended', out, None, [], False)
        except rc.ReportError as e:
            assert 'symlink' in str(e)
        else:
            raise AssertionError(f'linked {name} accepted')
        assert not out.exists()
    print('linked dump refused ok')


def test_missing_status_and_list_only(base: Path):
    root, session = make_install(base)
    (session / 'status.json').unlink()
    try:
        rc.build(session, root, 'minimal', base / 'out' / 'r5.zip', None, [], False)
    except rc.ReportError:
        pass
    else:
        raise AssertionError('missing status accepted')
    root, session = make_install(base / 'two')
    listing = rc.build(session, root, 'standard', Path('unused.zip'), None, [], True)
    assert not Path('unused.zip').exists() and listing['files']
    print('missing status and list-only ok')


def test_long_log_is_packed(base: Path):
    root, session = make_install(base)
    (root / 'logs' / 'totk.log').write_bytes(b'line\n' * (rc.LIMITS['log'] // 5 + 100))
    listing = rc.build(session, root, 'standard', Path('unused.zip'), None, [], True)
    assert listing['files']
    assert len(rc.read_tail(root / 'logs' / 'totk.log', rc.LIMITS['log'])) == rc.LIMITS['log']
    # a tail that starts inside a character, or holds bytes that are not UTF-8, grows when decoded
    for shift in range(3):
        (root / 'logs' / 'totk.log').write_bytes(b'x' * shift + '\u043a\u0430\u0434\u0440\n'.encode() * (rc.LIMITS['log'] // 9 + 100)
                                                  + b'\xff' * 1000)
        assert rc.build(session, root, 'standard', Path('unused.zip'), None, [], True)['files']
    print('long log ok')


def test_prune(base: Path):
    reports = base / 'reports'
    reports.mkdir(parents=True)
    for i in range(12):
        p = reports / f'report-{i:02d}.zip'
        p.write_bytes(b'x')
        os.utime(p, (1_000_000 + i, 1_000_000 + i))
    sessions = reports / 'sessions'
    for i in range(22):
        d = sessions / f's{i:02d}'
        d.mkdir(parents=True)
        os.utime(d, (1_000_000 + i, 1_000_000 + i))
    rc.prune(reports)
    assert len(list(reports.glob('report-*.zip'))) == rc.KEEP_ZIPS
    assert len(list(sessions.iterdir())) == rc.KEEP_SESSIONS
    print('prune ok')


def test_old_report_in_use(base: Path):
    """An old report or session folder held open costs nothing but itself: the new report is ready, the rest is tidied."""
    root, session = make_install(base)
    reports = root / 'reports'
    for i in range(12):
        write(reports / f'report-{i:02d}.zip', b'x')
        os.utime(reports / f'report-{i:02d}.zip', (1_000_000 + i, 1_000_000 + i))
    for i in range(22):
        write(reports / 'sessions' / f's{i:02d}' / 'status.json', '{}')
        os.utime(reports / 'sessions' / f's{i:02d}', (1_000_000 + i, 1_000_000 + i))
    unlink, rmtree = Path.unlink, rc.shutil.rmtree

    def held_file(self, *a, **k):
        if self.name == 'report-00.zip':
            raise PermissionError(13, 'in use', str(self))
        return unlink(self, *a, **k)

    def held_folder(path, *a, **k):
        if Path(path).name == 's00':
            raise PermissionError(13, 'in use', str(path))
        return rmtree(path, *a, **k)
    out = reports / 'report-new.zip'
    with mock.patch.object(Path, 'unlink', held_file), mock.patch.object(rc.shutil, 'rmtree', held_folder):
        code = rc.main(['--session', str(session), '--root', str(root), '--out', str(out), '--prune', str(reports)])
    assert code == 0, code
    assert 'status.json' in zip_names(out)
    left = sorted(p.name for p in reports.glob('report-*.zip'))
    assert left == ['report-00.zip'] + [f'report-{i:02d}.zip' for i in range(3, 12)] + ['report-new.zip'], left
    left = sorted(p.name for p in (reports / 'sessions').iterdir())
    assert left == ['s00'] + [f's{i:02d}' for i in range(3, 22)] + ['sess1'], left
    print('old report in use ok')


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        os.chdir(base)
        test_allowlist_and_scrub(base / 'a')
        test_config_summary(base / 'b')
        test_private_values(base / 'privacy')
        test_binary_with_user_is_dropped(base / 'c')
        test_binary_encodings(base / 'i')
        test_profile_folder_in_dump(base / 'm')
        test_utf16_log_scrub(base / 'd')
        test_trace_decoding(base / 'h')
        test_user_name_that_is_a_placeholder_word(base / 'j')
        test_refusals(base / 'e')
        test_linked_dump_refused(base / 'k')
        test_missing_status_and_list_only(base / 'f')
        test_prune(base / 'g')
        test_old_report_in_use(base / 'n')
        test_long_log_is_packed(base / 'l')
        os.chdir(ROOT)   # Windows cannot remove the folder it is standing in
    print('report_collect tests ok')
