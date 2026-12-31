"""launcher-lumen/mods/: installing a mod from a .zip. Builds the portable part with the host compiler and feeds it
archives made here, harmless and hostile. Usage: python tests/mod_install_test.py [compiler]
LUMEN_RUST_LIB=<liblumen_launcher.a> tests the installer of rust/ (rust/README.md) instead of the C++ one."""
import io
import os
import shutil
import stat
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'launcher-lumen'
ID = '0100F43008C44000'
failed = []


def check(ok, what, got=''):
    if not ok:
        failed.append(what)
        print('FAIL', what, got)


def build(work):
    cxx = sys.argv[1] if len(sys.argv) > 1 else shutil.which('clang++') or shutil.which('g++')
    exe = work / 'mod_install_cli'
    parts = [SRC / 'mods/mod_install.cpp', SRC / 'mods/mod_zip.cpp', SRC / 'slots/zip.cpp']
    if os.environ.get('LUMEN_RUST_LIB'):
        parts = [SRC / 'rust/mods_rs.cpp', os.environ['LUMEN_RUST_LIB'], '-lpthread', '-ldl']
    subprocess.run([cxx, '-std=c++17', '-O1', '-Wall', '-Werror', '-Wno-unused-function',
                    SRC / 'tests/mod_install_cli.cpp', *parts, '-o', exe], check=True)
    return exe


def make_zip(path, files, method=zipfile.ZIP_DEFLATED, zip64=False):
    with zipfile.ZipFile(path, 'w', method) as z:
        for name, data in files:
            info = zipfile.ZipInfo(name)
            info.compress_type = method
            with z.open(info, 'w', force_zip64=zip64) as f:
                f.write(data)


def tree(folder):
    return sorted(p.relative_to(folder).as_posix() for p in folder.rglob('*') if p.is_file())


def main():
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        exe = build(work)
        n = [0]

        def case(files, what='install', name='Pack.zip', mods=None, **kw):
            n[0] += 1
            game = work / f'case{n[0]}'
            mods = mods or game / 'mods'
            game.mkdir(exist_ok=True)
            archive = game / name
            if isinstance(files, bytes):
                archive.write_bytes(files)
            else:
                make_zip(archive, files, **kw)
            out = subprocess.run([exe, archive, mods, what], capture_output=True, check=True).stdout.decode()
            return out.splitlines(), mods

        # A killed launcher between rename(dst, old) and rename(fresh, dst).
        interrupted = work / 'interrupted'
        mods = interrupted / 'mods'
        old = interrupted / 'mods-staging/old/M/romfs/a'
        old.parent.mkdir(parents=True)
        old.write_bytes(b'original')
        fresh = interrupted / 'mods-staging/0/romfs/a'
        fresh.parent.mkdir(parents=True)
        fresh.write_bytes(b'new')
        def recover():
            return subprocess.run([exe, interrupted / 'missing.zip', mods, 'recover'],
                                  capture_output=True, check=True).stdout.decode().strip()
        check(recover() == 'recover ok', 'recover without another archive')
        check((mods / 'M/romfs/a').is_file() and
              (mods / 'M/romfs/a').read_bytes() == b'original', 'original mod restored')
        old.parent.mkdir(parents=True)
        old.write_bytes(b'older')
        check(recover() == 'recover ok' and (mods / 'M/romfs/a').read_bytes() == b'original',
              'published destination not overwritten')
        check(old.read_bytes() == b'older', 'old staging retained')
        # layouts
        big = os.urandom(200000) + b'abc' * 100000
        out, mods = case([('romfs/a/b.bin', big), ('readme.txt', b'hi')])
        check('installed Pack' in out, 'root layout', out)
        check(tree(mods / 'Pack') == ['readme.txt', 'romfs/a/b.bin'], 'root tree', tree(mods / 'Pack'))
        check((mods / 'Pack/romfs/a/b.bin').read_bytes() == big, 'deflate content')
        check(not (mods.parent / 'mods-staging').exists(), 'staging removed')

        out, mods = case([('Cool Mod v2/', b''), ('Cool Mod v2/romfs/x', b'1'), ('Cool Mod v2/exefs/a.pchtxt', b'2'),
                          ('outside.txt', b'no')])
        check('item Cool Mod v2|Cool Mod v2|2|0111' in out, 'wrapper folder', out)
        check(tree(mods) == ['Cool Mod v2/exefs/a.pchtxt', 'Cool Mod v2/romfs/x'], 'wrapper tree', tree(mods))

        out, mods = case([(f'atmosphere/contents/{ID}/romfs/y', b'1')], method=zipfile.ZIP_STORED)
        check(tree(mods) == [f'Pack/atmosphere/contents/{ID}/romfs/y'], 'atmosphere layout', tree(mods))
        out, mods = case([(f'SD/atmosphere/contents/{ID.lower()}/romfs/y', b'1')])
        check(tree(mods) == [f'Pack/atmosphere/contents/{ID.lower()}/romfs/y'], 'generic wrapper', tree(mods))
        out, mods = case([(f'My/{ID}/romfs/y', b'1')])
        check(tree(mods) == [f'My/{ID}/romfs/y'], 'title id folder', tree(mods))
        out, mods = case([('atmosphere/exefs_patches/fix/AB.ips', b'1')])
        check(tree(mods) == ['Pack/atmosphere/exefs_patches/fix/AB.ips'], 'exefs_patches', tree(mods))

        out, mods = case([('Red/romfs/a', b'1'), ('Blue/romfs/a', b'2'), ('__MACOSX/Red/romfs/._a', b'x')])
        check(tree(mods) == ['Blue/romfs/a', 'Red/romfs/a'], 'two mods, macOS junk', tree(mods))

        out, mods = case([('atmosphere/contents/0100F2C0115B6000/romfs/y', b'1')])
        check(out == ['probe other_game'], 'other game', out)
        out, mods = case([('textures/a.png', b'1')])
        check(out == ['probe no_mod'] and not mods.exists(), 'no romfs', out)

        # programs are left out and named
        out, mods = case([('M/romfs/a', b'1'), ('M/install.bat', b'x'), ('M/romfs/evil.DLL', b'x'), ('run.exe', b'x')])
        check(sorted(l for l in out if l.startswith('blocked')) ==
              ['blocked M/install.bat', 'blocked M/romfs/evil.DLL', 'blocked run.exe'], 'programs listed', out)
        check(tree(mods) == ['M/romfs/a'], 'programs not installed', tree(mods))

        # hostile names: the whole archive is refused and nothing appears anywhere
        for bad in ('romfs/../../escape', '../romfs/a', '/romfs/a', 'C:/romfs/a', 'romfs\\..\\..\\a', 'romfs/a:stream',
                    'romfs/NUL', 'romfs/com1.txt', 'romfs/a. /b', 'romfs/trail.'):
            out, mods = case([('romfs/ok', b'1'), (bad, b'2')])
            check(out == ['probe unsafe'] and not mods.exists(), f'refused {bad!r}', out)
        out, mods = case([('romfs/A', b'1'), ('romfs/a', b'2')])
        check(out == ['probe unsafe'], 'two names, one file', out)
        out, mods = case([('romfs/a', b'1'), ('romfs/a/b', b'2')])
        check(out == ['probe unsafe'], 'file used as folder', out)
        out, mods = case([('romfs/a/b', b'1'), ('romfs/a', b'2')])
        check(out == ['probe unsafe'], 'folder used as file', out)
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, 'w') as z:
            z.writestr('romfs/ok', b'1')
            link = zipfile.ZipInfo('romfs/link')
            link.create_system = 3
            link.external_attr = (stat.S_IFLNK | 0o777) << 16
            z.writestr(link, '/etc/passwd')
        out, mods = case(buf.getvalue())
        check(out == ['probe unsafe'], 'symlink', out)

        # size limit: the directory claims 17 GiB
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, 'w') as z:
            z.writestr('romfs/a', b'1')
        data = bytearray(buf.getvalue())
        cd = data.rindex(b'PK\x01\x02')
        data[cd + 24:cd + 28] = (0xFFFFFFFE).to_bytes(4, 'little')
        out, mods = case(bytes(data))
        check(out[-1].startswith('apply corrupt'), 'declared size is checked while unpacking', out)
        check(not (mods / 'Pack').exists() and not (mods.parent / 'mods-staging').exists(), 'nothing left', tree(mods))
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, 'w') as z:
            for i in range(5):
                z.writestr(f'romfs/{i}', b'1')
        data = bytearray(buf.getvalue())
        at = 0
        for _ in range(5):
            at = data.index(b'PK\x01\x02', at + 1)
            data[at + 24:at + 28] = (0xFFFFFFFE).to_bytes(4, 'little')
        out, mods = case(bytes(data))
        check(out == ['probe too_big'], 'over 16 GiB', out)

        # damaged and foreign archives
        out, mods = case(b'not a zip at all, just text', name='x.zip')
        check(out == ['probe corrupt'], 'not a zip', out)
        out, mods = case(b'Rar!', name='x.rar')
        check(out == ['probe not_zip'], 'rar', out)
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, 'w') as z:
            z.writestr('romfs/a', b'hello world')
        out, mods = case(buf.getvalue().replace(b'hello world', b'hellO world'))
        check(out[-1].startswith('apply corrupt'), 'bad CRC', out)

        # zip64 records
        out, mods = case([('romfs/a', b'z' * 1000)], zip64=True)
        check('installed Pack' in out and (mods / 'Pack/romfs/a').read_bytes() == b'z' * 1000, 'zip64', out)

        # an installed mod stays unless the player says so
        out, mods = case([('romfs/a', b'old'), ('romfs/gone', b'1')])
        out, _ = case([('romfs/a', b'new')], mods=mods)
        check('item Pack||1|1100' in out and (mods / 'Pack/romfs/a').read_bytes() == b'old', 'kept by default', out)
        out, _ = case([('romfs/a', b'new')], 'cancel', mods=mods, name='Other.zip')
        check(out[-1].startswith('apply cancelled') and tree(mods) == ['Pack/romfs/a', 'Pack/romfs/gone'],
              'cancel changes nothing', out)
        out, _ = case([('romfs/a', b'new')], 'replace', mods=mods)
        check(tree(mods) == ['Pack/romfs/a'] and (mods / 'Pack/romfs/a').read_bytes() == b'new', 'replaced', tree(mods))

        # a replacement cut off between its two renames: the old mod comes back, and still counts as installed
        out, mods = case([('romfs/a', b'1')], name='Seed.zip')
        aside = mods.parent / 'mods-staging/old/Lost/romfs'
        aside.mkdir(parents=True)
        (aside / 'a').write_bytes(b'old')
        out, _ = case([('romfs/a', b'new')], mods=mods, name='Lost.zip')
        check('item Lost||1|1100' in out and (mods / 'Lost/romfs/a').read_bytes() == b'old', 'old mod restored', out)

        # a link in the place of a mod: the link goes, its target stays
        if os.name != 'nt':
            out, mods = case([('romfs/a', b'1')], name='Seed.zip')
            target = work / 'precious'
            target.mkdir()
            (target / 'keep').write_bytes(b'k')
            (mods / 'Linked').symlink_to(target)
            out, _ = case([('romfs/a', b'2')], 'replace', name='Linked.zip', mods=mods)
            check((target / 'keep').read_bytes() == b'k' and not (target / 'romfs').exists(), 'link not followed', out)

        # the staging folder lies beside mods, also when the setting ends in a separator
        out, mods = case([('romfs/a', b'1')])
        aside = mods.parent / 'mods-staging/old/Lost/romfs'
        aside.mkdir(parents=True)
        (aside / 'a').write_bytes(b'old')
        subprocess.run([exe, mods.parent / 'missing.zip', f'{mods}{os.sep}', 'recover'], capture_output=True, check=True)
        check((mods / 'Lost/romfs/a').is_file(), 'staging beside mods with a trailing separator', tree(mods.parent))

        # UTF-8 names
        out, mods = case([('Мод/romfs/файл', b'1')])
        check(tree(mods) == ['Мод/romfs/файл'], 'cyrillic', tree(mods))

    print('mod_install_test:', 'FAILED' if failed else 'ok')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
