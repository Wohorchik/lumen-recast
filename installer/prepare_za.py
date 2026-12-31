"""Headless --prepare for Pokemon Legends: Z-A 2.0.2, called by LumenRecast.exe --prepare (and by RecompLauncher's prepare step).

  python installer/prepare_za.py --base GAME.nsz --update UPDATE.nsz --keys prod.keys [--dlc DLC.nsp] [--out DIR]
  python installer/prepare_za.py --dlc-only --dlc DLC.nsp --keys prod.keys [--out DIR]   (DLC added to a ready game)

Steps, each stopping with its own exit code:
  0  ready: the game is built in --out (the folder LumenRecast.exe starts the game from)
  1  the ExeFS is missing or unreadable
  2  the game is not 2.0.2: the message names the file, the expected Build ID and the one found
  3  lifting or build_game.py failed (see its output)
  4  extracting the ExeFS or RomFS from the player's files failed
  5  this PC or folder cannot hold the setup: no AVX2 (checked by LumenRecast.exe), a folder that cannot be written,
     too little free space; or another setup or update is running in the release folder (updater/folder_lock.py)

Every failure also writes a short Russian explanation to logs/prepare-error.txt of --root, which the launcher shows.
It is fixed text: never an exception's text, which could quote the player's files or keys.

The Mega Dimension DLC (--dlc, optional) is unpacked by tools/za_dlc.py after the RomFS. Its failure does not fail the
setup: the game is built without the DLC, and logs/prepare-dlc.txt of --root holds the line for the launcher
(the line also says when the DLC is in place). With --dlc-only only that step runs, on a game folder that is ready,
and a failure is exit code 4 with the same line in logs/prepare-error.txt too.

Layout of --out after a successful run (the game folder):
  lumen.exe, totk-*.dll and the runtime's files from build_game.py, romfs-index.bin
  exefs/                 the 2.0.2 ExeFS (main, main.npdm, rtld, sdk)
  romfs/                 romfs.bin and index.json of the base game with the 2.0.2 update merged
  aoc/0100f43008c45002/  the Mega Dimension DLC's RomFS (keyfile.dat), only with --dlc; aoc/dlc-report.json
  tools/prepare_shaders.py, data/za-shader-list.bin   the first-start shader preparation (only with ooz/ooz.pyd, fetched with --ooz-consent)
  pipeline-keys-starter.bin  the starter pipeline key set (280 records)
  ui-icons-<style>.bin   the button prompt tables (pc, ps, ps-label, xbox, xbox-label: runtime/ui_icons.c), drawn by
                         tools/make_za_icons.py from the player's own RomFS; needs ooz, so only with --ooz-consent.
                         A failure here leaves the game's own prompts and does not fail the setup.
  shared-fonts-fallback/ stand-ins for the console's system fonts, made from the PC's Windows fonts when the folder
                         has no shared-fonts (tools/make_fallback_fonts.py)
  .lumen-ready           written last, only after the build succeeded; holds the release's VERSION, which the launcher
                         compares with its own to see a game built by another release

The release folder (--root) carries everything this needs: tools/, recomp/, games/, runtime/ (libtotkrt.a and the
install-side sources), llvm/, bin/ (hactool.exe, ninja.exe) and runtime/deps/. Nothing is fetched.

The 2.0.2 check reads the Build ID and title ID (installer/za_check.py). No SHA-256 of the player's files is shipped:
the expected module hashes are written to a local file in --out from the player's own ExeFS.
Shader preparation itself runs at the game's first start (runtime/boot.c), with a progress window.
"""
import argparse
import errno
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent / 'updater'))
import za_check  # noqa: E402
from folder_lock import FolderBusy, FolderLock  # noqa: E402

OK, MISSING, NOT_2_0_2, BUILD_FAILED, EXTRACT_FAILED, PC_PROBLEM = 0, 1, 2, 3, 4, 5
# free space asked for before starting: with the RomFS still to extract (unpacked NSPs, RomFS, lifted code, build), and
# for a rebuild that has it already
SPACE_FULL, SPACE_REBUILD = 20 * 2**30, 3 * 2**30
READY_MARKER = '.lumen-ready'
GAME_VERSION = 'v202'
# shipped in the release's shader-prep/ folder, copied next to lumen.exe at prepare time
# ooz is not in the release (GPLv3): fetched on the player's PC with --ooz-consent (see fetch_ooz).
SHADER_PAYLOAD = [('prepare_shaders.py', 'tools/prepare_shaders.py'),
                  ('za-shader-list.bin', 'data/za-shader-list.bin'),
                  ('pipeline-keys-starter.bin', 'pipeline-keys-starter.bin')]


def tr(ru, en):
    """The player's text in the launcher's language: it passes LUMEN_UI_LANG (launcher.cpp, prepare_start)."""
    return en if os.environ.get('LUMEN_UI_LANG') == 'en' else ru


def fail(root, code, why):
    """Writes the player's explanation for the launcher and returns the exit code."""
    try:
        (root / 'logs').mkdir(parents=True, exist_ok=True)
        (root / 'logs' / 'prepare-error.txt').write_text(why, encoding='utf-8')
    except OSError:
        pass   # the launcher then shows the exit code
    return code


def dlc_note(root, text):
    """logs/prepare-dlc.txt: the launcher's line about the DLC (written on success and on failure)."""
    try:
        (root / 'logs').mkdir(parents=True, exist_ok=True)
        (root / 'logs' / 'prepare-dlc.txt').write_text(text, encoding='utf-8')
    except OSError:
        pass


def add_dlc(root, dlc, keys, out, work):
    """Unpacks the player's Mega Dimension DLC into out/aoc/; returns None or the player's line on failure."""
    import za_dlc
    if za_dlc.installed(out):
        print(f'prepare: DLC already in {za_dlc.target_folder(out)}; unpacking it again from {dlc.name}')
    try:
        za_dlc.extract(dlc, keys, out, work, log=lambda line: print(f'prepare: {line}', flush=True))
    except za_dlc.DlcError as e:
        print(f'prepare: DLC not added ({e.kind}): {no_secrets(e)}', file=sys.stderr)
        dlc_note(root, e.player + tr(' Игра установлена без DLC.',
                ' The game was installed without the DLC.'))
        return e.player
    except (SystemExit, Exception) as e:   # NSZ unpacking, disk errors: the game itself is not affected
        print(f'prepare: DLC not added: {no_secrets(e)}', file=sys.stderr)
        why = tr(('Не удалось распаковать DLC. Проверьте, что выбран свой дамп DLC Mega Dimension и свой prod.keys. '
               'Игра установлена без DLC.'),
                ('Could not unpack the DLC. Check that you picked your own Mega Dimension DLC dump and your own prod.keys. '
                'The game was installed without the DLC.'))
        dlc_note(root, why)
        return why
    dlc_note(root, tr('DLC Mega Dimension установлено. На титульном экране игры должно появиться сообщение о готовом DLC.',
                'The Mega Dimension DLC is installed. The title screen should show a message that the DLC is ready.'))
    return None


def no_secrets(e):
    return re.sub(r'[0-9A-Fa-f]{32,}', '<hex removed>', str(e))


def left_unpacked(sources, work, romfs):
    """What a failed or cancelled setup left: the unpacked NSPs that za_recon.plain_container will take as they are for
    sources ({tag: NSP or NSZ}). The files that nothing takes up again are deleted, so that they do not count against
    the free space: half unpacked NSPs, NSPs of another file, and the RomFS extractor's unfinished folders."""
    for name in ('.partial', '.work'):
        shutil.rmtree(romfs.with_name(romfs.name + name), ignore_errors=True)
    usable = []
    for tag, source in sources.items():
        nsp = work / f'{tag}.unpacked.nsp'
        try:
            nsp.with_name(nsp.name + '.part').unlink(missing_ok=True)
            if not nsp.is_file() or any(nsp.samefile(f) for f in sources.values()):   # picked as the game file itself
                continue
            import ncz
            if ncz.compressed(source) and ncz.unpacked_size(source) == nsp.stat().st_size:
                usable.append(nsp)
            else:
                nsp.unlink()
        except (SystemExit, Exception) as e:   # an unreadable source or a file in use: it only does not count
            print(f'prepare: {nsp.name} of an earlier run left alone: {no_secrets(e)}', file=sys.stderr)
    return usable


def pc_problem(folders, need, have=()):
    """Why the setup cannot run here, or None. have: files of an earlier run that this one need not write again; they
    count on the drive they are on. The CPU is checked by LumenRecast.exe before it starts this."""
    full = need
    for folder in folders:
        try:
            folder.mkdir(parents=True, exist_ok=True)
            probe = folder / 'write-test.tmp'
            probe.write_bytes(b'x')
            probe.unlink()
        except OSError:
            return tr((f'Нельзя записать файлы в папку {folder}. Распакуйте Lumen Recast в обычную папку, '
                    'не в Program Files.'),
                (f'Cannot write files to the folder {folder}. Unpack Lumen Recast into an ordinary folder, '
                    'not Program Files.'))
        free = shutil.disk_usage(folder).free
        need = full - sum(p.stat().st_size for p in have if p.stat().st_dev == folder.stat().st_dev)
        if free < need:
            return tr((f'Мало места на диске {folder.anchor}: свободно {free / 2**30:.1f} ГБ, '
                    f'нужно около {need / 2**30:.0f} ГБ.'),
                (f'Not enough space on drive {folder.anchor}: {free / 2**30:.1f} GB free, '
                    f'about {need / 2**30:.0f} GB needed.'))
    return None


def extract_hint(e):
    """The explanation for a failed extraction."""
    text = str(e).lower()
    if getattr(e, 'errno', None) == 28 or 'no space left' in text or 'gib free' in text:
        return tr('Не хватило места на диске при распаковке. Освободите около 20 ГБ и повторите.',
                'Ran out of disk space while unpacking. Free about 20 GB and try again.')
    if any(k in text for k in ('titlekek', 'key_area_key', 'master_key', 'header_key')):
        return tr(('В prod.keys не хватает нужных ключей. Снимите свежий prod.keys со своей консоли '
                '(прошивка не старее той, что нужна обновлению 2.0.2).'),
                ('prod.keys lacks the needed keys. Dump a fresh prod.keys from your console '
                '(firmware no older than update 2.0.2 requires).'))
    return tr(('Не удалось распаковать файлы игры. Проверьте, что выбраны сама игра, обновление 2.0.2 и свой '
            'prod.keys, и что файлы скачаны с консоли целиком.'),
                ('Could not unpack the game files. Check that you picked the game itself, update 2.0.2 and your own '
            'prod.keys, and that the files were dumped from the console completely.'))


def put_exefs(exefs, game_exefs, expected, move):
    """The checked ExeFS as game_exefs, unless the same files are there. Compared by hash with expected (the file
    za_check.write_local_expected wrote): a folder left by a stopped copy can hold main and lack or cut the rest."""
    hashes = json.loads(Path(expected).read_text(encoding='utf-8'))['exefs_sha256']

    def same(name, want):
        p = game_exefs / name
        return p.is_file() and hashlib.sha256(p.read_bytes()).hexdigest() == want
    if all(same(name, want) for name, want in hashes.items()):
        return
    part = game_exefs.with_name(game_exefs.name + '.partial')
    if part.exists():
        shutil.rmtree(part)
    if move:
        shutil.move(str(exefs), str(part))
    else:
        shutil.copytree(exefs, part)
    if game_exefs.exists():
        shutil.rmtree(game_exefs)
    os.replace(part, game_exefs)


def lifter_stamp(root):
    """Changes with the lifter and its patches, so an updated release lifts the game again."""
    h = hashlib.sha256()
    for p in sorted((root / 'recomp').rglob('*')):
        if p.is_file() and p.suffix in ('.py', '.txt'):
            h.update(p.relative_to(root).as_posix().encode() + b'\0' + p.read_bytes())
    return h.hexdigest()


def make_fonts(root, out):
    """The game asks for the console's shared fonts at start and stops without them. A folder that has none gets
    stand-ins made from this PC's Windows fonts (tools/make_fallback_fonts.py); the launcher points the game at them.
    Fonts the player put in shared-fonts/ are left alone. A failure does not fail the setup: the game then says which
    font is missing."""
    if any((out / d / '0-standard.bfttf').is_file() for d in ('shared-fonts', 'shared-fonts-fallback')):
        return
    windows = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'Fonts'
    cmd = [sys.executable, str(root / 'tools' / 'make_fallback_fonts.py'), '--fonts', str(windows),
           '--out', str(out / 'shared-fonts-fallback')]
    if subprocess.run(cmd).returncode != 0:
        print('prepare: warning: no stand-in fonts were made; the game needs shared-fonts in its folder',
              file=sys.stderr)


def copy_shader_payload(root, out):
    """Copies the first-start shader preparation next to lumen.exe. Missing files only cost that preparation."""
    src_dir = root / 'shader-prep'
    for name, dst in SHADER_PAYLOAD:
        src = src_dir / name
        if not src.is_file():
            print(f'prepare: warning: {src} missing; the first-start shader preparation will not run', file=sys.stderr)
            continue
        target = out / dst
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, target)


def drop_warmup_without_ooz(out):
    """Without ooz the first-start preparation can only fail, and the game (runtime/boot.c) would start it and say
    "failed" at every start: it is not started when its script and list are not there. A later setup with ooz puts them
    back. The starter pipeline keys stay: they need no ooz."""
    if (out / 'ooz' / 'ooz.pyd').is_file():
        return
    for name in ('tools/prepare_shaders.py', 'data/za-shader-list.bin'):
        try:
            (out / name).unlink(missing_ok=True)
        except OSError as e:   # a virus scanner can hold the file just copied; it costs only the message
            print(f'prepare: warning: {name} could not be removed ({e}); the game will say that the shader preparation '
                  'failed', file=sys.stderr)


# the runtime's DLLs and the shader translator, from the release's bin/ (the game does not start without the DLLs)
BIN_PAYLOAD = ['SDL3.dll', 'libopus-0.dll', 'totk_xlate.exe', 'totk_xlate.id']


def copy_bin_payload(root, out):
    for name in BIN_PAYLOAD:
        src = root / 'bin' / name
        if not src.is_file():
            raise SystemExit(f'prepare: {src} missing from the release folder')
        shutil.copyfile(src, out / name)


def fetch_ooz(root, out, consent):
    """The Oodle decompressor for the warm-up: ooz/ooz.pyd (pyooz 0.0.8, GPLv3) from PyPI, with the player's consent,
    hash-checked by shader-prep/ooz_fetch.py. The release does not carry it. Without it there is no warm-up
    (drop_warmup_without_ooz) and the game builds its shaders while it is played."""
    if (out / 'ooz' / 'ooz.pyd').is_file():
        return
    if not consent:
        print('prepare: no download of ooz (the warm-up needs it); the first start skips the shader warm-up', flush=True)
        return
    print('prepare: fetching ooz', flush=True)   # the launcher's progress line looks for it
    sys.path.insert(0, str(root / 'shader-prep'))
    import ooz_fetch
    try:
        ooz_fetch.ensure_ooz(str(out), ask_consent=lambda question: True, log=print)
    except ooz_fetch.OozFetchError as e:
        print(f'prepare: ooz not fetched: {e}', file=sys.stderr, flush=True)


# Bump with a change to how the tables are drawn that the script's bytes do not show (the stamp hashes the script).
ICONS_VERSION = 1
ICONS_STAMP = 'ui-icons.stamp'


def icons_stamp(root, romfs):
    """The drawing script, its version and the RomFS the tables were drawn from: a new release or another dump draws them
    again, a rebuild with the same ones skips the ~30 s survey."""
    h = hashlib.sha256(f'{ICONS_VERSION}\0'.encode())
    h.update((root / 'tools' / 'make_za_icons.py').read_bytes())
    index = romfs / 'index.json'
    h.update(index.read_bytes() if index.is_file() else b'-')
    return h.hexdigest()


def make_prompt_icons(root, out, romfs):
    """The button prompt tables next to romfs-index.bin (out). Never fails the setup: without them the game shows its
    own prompts, and the F1 menu says the files are missing. Returns True when the tables are there."""
    import make_za_icons
    styles = list(make_za_icons.STYLES)
    stamp_file = out / ICONS_STAMP
    try:
        stamp = icons_stamp(root, romfs)
    except OSError as e:
        print(f'prepare: warning: button prompts skipped ({e})', file=sys.stderr, flush=True)
        return False
    have = all((out / f'ui-icons-{st}.bin').is_file() for st in styles)
    if have and stamp_file.is_file() and stamp_file.read_text(encoding='ascii').strip() == stamp:
        return True
    ooz_dir = out / 'ooz'
    if not (ooz_dir / 'ooz.pyd').is_file() and not any(ooz_dir.glob('ooz*.so')):
        print('prepare: no ooz, so no Xbox, PlayStation or keyboard button prompts (the game keeps its own)', flush=True)
        return False
    romfs_bin, index_json = romfs / 'romfs.bin', romfs / 'index.json'
    print('prepare: drawing the button prompts (Xbox, PlayStation, keyboard)...', flush=True)
    stamp_file.unlink(missing_ok=True)
    try:
        make_za_icons.make_all(str(romfs_bin), str(index_json), str(out), str(ooz_dir), styles)
    except (SystemExit, Exception) as e:   # the game still runs with its own prompts
        print(f'prepare: warning: the button prompts were not drawn: {no_secrets(e)}', file=sys.stderr, flush=True)
        return False
    stamp_file.write_text(stamp + '\n', encoding='ascii')
    return True


def make_move_places(out, romfs):
    """The move diamonds' places for a pad played by label (romfs-places-xbox next to romfs-index.bin), from the
    player's own RomFS and mods. Never fails the setup: without them the game shows the Switch places. The launcher runs
    the same step before every start, so a changed mod or language is picked up there."""
    try:
        import make_za_places
        print(f'prepare: {make_za_places.sync(out, romfs)}', flush=True)
    except (SystemExit, Exception) as e:
        print(f'prepare: warning: the move places were not written: {no_secrets(e)}', file=sys.stderr, flush=True)


def make_far_houses(out, romfs, distance):
    """The optional mod that keeps detailed buildings farther away (--far-houses), from the player's own RomFS. Never
    fails the setup: without it the game looks as it does on the console."""
    try:
        import make_za_far_houses
        line = make_za_far_houses.sync(out, romfs, distance or make_za_far_houses.DISTANCE)
        print(f'prepare: {line}', flush=True)
    except (SystemExit, Exception) as e:
        print(f'prepare: warning: the far houses mod was not written: {no_secrets(e)}', file=sys.stderr, flush=True)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--root', type=Path, default=HERE.parent, help='the release folder (or the repository)')
    ap.add_argument('--exefs', type=Path, help='the extracted 2.0.2 ExeFS; skips extracting it from --update')
    ap.add_argument('--base', '--game', dest='base', type=Path, help='the base game NSP/NSZ (title 0100F43008C44000); RecompLauncher passes it as --game')
    ap.add_argument('--update', type=Path, help='the 2.0.2 update NSP/NSZ (title 0100F43008C44800)')
    ap.add_argument('--keys', type=Path, help='prod.keys of the player (never printed)')
    ap.add_argument('--hactool', type=Path, help='hactool.exe (default: bin/hactool.exe of the release)')
    ap.add_argument('--out', type=Path, help='game folder (default: build/lumen-prepare of the release)')
    ap.add_argument('--work', type=Path, help='scratch folder (default: prepare-work inside --out; unpacked NSPs are deleted at the end)')
    ap.add_argument('--gen', type=Path, help='generated C of 2.0.2 (default: lifted into the scratch folder)')
    ap.add_argument('--romfs', type=Path, help='an already extracted RomFS folder: skips extracting it from --base/--update')
    ap.add_argument('--toolchain', type=Path, help='llvm-mingw directory (default: llvm/ of the release)')
    ap.add_argument('--ninja', type=Path, help='ninja.exe (default: bin/ninja.exe of the release)')
    ap.add_argument('--deps', type=Path, help='Vulkan, SDL3, Opus, libvpx and VMA headers and libraries (default: runtime/deps)')
    ap.add_argument('--runtime-lib', type=Path, help='libtotkrt.a (default: runtime/libtotkrt.a of the release)')
    ap.add_argument('--check-only', action='store_true', help='only the version check and the local hash file')
    ap.add_argument('--ooz-consent', action='store_true', help='the player agreed to download ooz (GPLv3, PyPI) for the warm-up')
    ap.add_argument('--no-prompts', action='store_true', help='skip drawing the Xbox, PlayStation and keyboard prompts')
    ap.add_argument('--far-houses', type=int, choices=range(200, 1001), metavar='METRES', nargs='?', const=0,
                    help='also write the optional far houses mod: detailed buildings up to METRES away (200 to 1000)')
    ap.add_argument('--dlc', type=Path, help="the player's Mega Dimension DLC NSP/NSZ (data id 0100F43008C45002), optional")
    ap.add_argument('--dlc-only', action='store_true', help='only unpack --dlc into a game folder that is ready')
    a = ap.parse_args(argv)

    root = a.root.resolve()
    lock = FolderLock(root)
    try:
        lock.__enter__()
    except FolderBusy:
        print('prepare: another setup or update is running in this folder', file=sys.stderr)
        return fail(root, PC_PROBLEM, tr('В этой папке уже идёт установка или обновление. Дождитесь её окончания и повторите.',
                'A setup or an update is already running in this folder. Wait for it to finish and try again.'))
    except OSError:
        return guarded(a, root)   # a folder that cannot be written: its own check says so
    try:
        return guarded(a, root)
    finally:
        lock.__exit__()


def guarded(a, root):
    """prepare() with an explanation for the player also when a step stops on a file error it has no text of its own for."""
    try:
        return prepare(a, root)
    except OSError as e:
        print(f'prepare: stopped: {no_secrets(e)}', file=sys.stderr)
        if e.errno == errno.ENOSPC:
            return fail(root, PC_PROBLEM, tr('Не хватило места на диске. Освободите место и повторите установку.',
                'Not enough disk space. Free some and run the setup again.'))
        return fail(root, PC_PROBLEM, tr('Не удалось прочитать или записать файл в папке Lumen Recast. Закройте игру и '
                    'программы, которые могут держать файлы (антивирус, проводник), и повторите.',
                'Could not read or write a file in the Lumen Recast folder. Close the game and '
                    'programs that may hold files (antivirus, Explorer) and try again.'))


def prepare(a, root):
    out = (a.out or root / 'build' / 'lumen-prepare').resolve()
    work = (a.work or out / 'prepare-work').resolve()
    hactool = a.hactool or root / 'bin' / 'hactool.exe'
    toolchain = a.toolchain or root / 'llvm'
    ninja = a.ninja or root / 'bin' / 'ninja.exe'
    deps = a.deps or root / 'runtime' / 'deps'
    runtime_lib = a.runtime_lib or root / 'runtime' / 'libtotkrt.a'
    exefs_is_ours = a.exefs is None
    exefs = a.exefs

    sys.path.insert(0, str(root / 'tools'))   # za_recon, extract_game_romfs, build_game
    for given in (a.base, a.update, a.keys):
        if given and not given.is_file():
            print(f'prepare: {given}: no such file', file=sys.stderr)
            return fail(root, MISSING, tr(f'Файл не найден: {given}',
                f'File not found: {given}'))
    if (a.dlc or a.dlc_only) and not (a.dlc and a.keys):
        print('prepare: --dlc needs --keys (and --dlc-only needs --dlc)', file=sys.stderr)
        return fail(root, MISSING, tr('Для DLC укажите файл DLC Mega Dimension и prod.keys.',
                'For the DLC, pick the Mega Dimension DLC file and prod.keys.'))
    if a.dlc_only:
        if not a.dlc.is_file():
            print(f'prepare: {a.dlc}: no such file', file=sys.stderr)
            return fail(root, MISSING, tr(f'Файл не найден: {a.dlc}',
                f'File not found: {a.dlc}'))
        if not (out / READY_MARKER).is_file():
            print(f'prepare: {out} is not a ready game folder; run the full setup with --dlc', file=sys.stderr)
            return fail(root, MISSING, tr('Сначала установите игру, потом добавляйте DLC.',
                'Install the game first, then add the DLC.'))
        why = add_dlc(root, a.dlc, a.keys, out, work)
        return fail(root, EXTRACT_FAILED, why) if why else OK
    if not a.check_only:
        extracted = a.romfs is not None or (out / 'romfs' / 'index.json').is_file()
        if extracted:
            why = pc_problem([out, work], SPACE_REBUILD)
        else:
            sources = {tag: f for tag, f in (('base', a.base), ('update', a.update)) if f}
            why = pc_problem([out, work], SPACE_FULL, left_unpacked(sources, work, out / 'romfs'))
        if why:
            print(f'prepare: {why}', file=sys.stderr)
            return fail(root, PC_PROBLEM, why)
    if exefs is None:
        if not (a.update and a.keys):
            print('prepare: give --exefs, or --update and --keys to extract it', file=sys.stderr)
            return fail(root, MISSING, tr('Не указаны обновление 2.0.2 (--update) и prod.keys (--keys).',
                'Update 2.0.2 (--update) and prod.keys (--keys) are not given.'))
        try:
            import za_recon
            # an NSZ holds compressed NCZ entries: unpack it to an NSP first, the extractor reads only .nca
            work.mkdir(parents=True, exist_ok=True)
            container = za_recon.plain_container(a.update, work, 'update')
            exefs = za_recon.extract_exefs(container, a.keys, work, 'update', update=True)
        except (SystemExit, Exception) as e:
            print(f'prepare: extracting the ExeFS failed: {no_secrets(e)}', file=sys.stderr)
            return fail(root, EXTRACT_FAILED, extract_hint(e))
    try:
        za_check.check_exefs(exefs)
    except za_check.VersionMismatch as e:
        msg = str(e)
        print(f'prepare: {msg}', file=sys.stderr)
        if 'does not match' in msg or 'not found' in msg or 'not an' in msg:
            return fail(root, NOT_2_0_2, tr('Это не версия 2.0.2. Нужны Pokémon Legends: Z-A и обновление 2.0.2.',
                'This is not version 2.0.2. Pokémon Legends: Z-A and update 2.0.2 are needed.'))
        return fail(root, MISSING, tr('Файлы игры не читаются. Укажите обновление 2.0.2 ещё раз.',
                'The game files cannot be read. Pick update 2.0.2 again.'))
    except OSError as e:
        print(f'prepare: cannot read the ExeFS: {e}', file=sys.stderr)
        return fail(root, MISSING, tr('Файлы игры не читаются. Укажите обновление 2.0.2 ещё раз.',
                'The game files cannot be read. Pick update 2.0.2 again.'))

    out.mkdir(parents=True, exist_ok=True)
    if not a.check_only:
        (out / READY_MARKER).unlink(missing_ok=True)   # a rerun starts unready until the build succeeds again
    expected = za_check.write_local_expected(exefs, out / 'expected-local.json')
    print(f'prepare: 2.0.2 confirmed; local module hashes in {expected}')
    if a.check_only:
        return OK

    # ---- the game folder: exefs/ and romfs/ beside lumen.exe, where the runtime looks by default
    game_exefs = out / 'exefs'
    put_exefs(exefs, game_exefs, expected, move=exefs_is_ours)
    romfs = a.romfs
    if romfs is None:
        romfs = out / 'romfs'
        if not (romfs / 'index.json').is_file():
            if not (a.base and a.update and a.keys and hactool.is_file()):
                print('prepare: give --romfs, or --base, --update, --keys (and bin/hactool.exe) to extract the RomFS',
                      file=sys.stderr)
                return fail(root, EXTRACT_FAILED, tr('Укажите игру (--base), обновление 2.0.2 (--update) и prod.keys (--keys).',
                'Give the game (--base), update 2.0.2 (--update) and prod.keys (--keys).'))
            try:
                import extract_game_romfs
                import za_recon
                # NSZ files hold compressed NCZ entries: unpack both to NSP first, as for the ExeFS
                work.mkdir(parents=True, exist_ok=True)
                base_nsp = za_recon.plain_container(a.base, work, 'base')
                update_nsp = za_recon.plain_container(a.update, work, 'update')
                if romfs.exists():
                    shutil.rmtree(romfs)   # an unfinished earlier extraction; the extractor needs a new folder
                code = extract_game_romfs.main(['--game', 'za', '--base', str(base_nsp), '--update', str(update_nsp),
                                                '--keys', str(a.keys), '--hactool', str(hactool), '--out', str(romfs)])
            except (SystemExit, Exception) as e:
                print(f'prepare: extracting the RomFS failed: {no_secrets(e)}', file=sys.stderr)
                return fail(root, EXTRACT_FAILED, extract_hint(e))
            if code not in (None, 0):
                print('prepare: extracting the RomFS failed', file=sys.stderr)
                return fail(root, EXTRACT_FAILED, extract_hint(''))

    # ---- the Mega Dimension DLC, when given: its failure leaves the game without it, the setup goes on
    if a.dlc:
        add_dlc(root, a.dlc, a.keys, out, work)

    # ---- lift the 2.0.2 ExeFS to C (recomp/gen.py), unless a lifted folder was given
    gen = a.gen
    if gen is None:
        gen = work / 'gen'
        stamp_file, stamp = work / 'gen.stamp', lifter_stamp(root)
        made_by = stamp_file.read_text(encoding='ascii') if stamp_file.is_file() else None
        if not (gen / 'layout.json').is_file() or made_by != stamp:
            stamp_file.unlink(missing_ok=True)
            if gen.exists():
                shutil.rmtree(gen)   # lifted by another release
            work.mkdir(parents=True, exist_ok=True)
            patches = root / 'recomp' / f'patches-{GAME_VERSION}.txt'
            cmd = [sys.executable, str(root / 'recomp' / 'gen.py'), '--exefs', str(game_exefs), '--out', str(gen),
                   '--patches', str(patches)]
            print('prepare: lifting the ExeFS to C (about 5 minutes)...', flush=True)
            if subprocess.run(cmd).returncode != 0:
                print('prepare: recomp/gen.py failed', file=sys.stderr)
                return fail(root, BUILD_FAILED, tr('Не удалось подготовить код игры.',
                'Could not prepare the game code.'))
            stamp_file.write_text(stamp, encoding='ascii')

    try:
        copy_bin_payload(root, out)
        copy_shader_payload(root, out)
    except OSError as e:   # the running game holds its DLLs
        print(f'prepare: copying the runtime files failed: {e}', file=sys.stderr)
        return fail(root, BUILD_FAILED, tr('Не удалось записать файлы порта в папку игры. Закройте игру, если она '
                    'запущена, проверьте свободное место и повторите.',
                'Could not write the port files to the game folder. Close the game if it '
                    'is running, check the free space and try again.'))
    fetch_ooz(root, out, a.ooz_consent)
    drop_warmup_without_ooz(out)

    # ---- build lumen.exe into the game folder
    cmd = [sys.executable, str(root / 'tools' / 'build_game.py'), '--game', 'za', '--version', GAME_VERSION,
           '--gen', str(gen), '--out', str(out), '--expected', str(expected),
           '--exefs', str(game_exefs), '--romfs', str(romfs),
           '--runtime-lib', str(runtime_lib), '--toolchain', str(toolchain), '--ninja', str(ninja),
           '--deps', str(deps)]
    if subprocess.run(cmd).returncode != 0:
        print('prepare: build_game.py failed', file=sys.stderr)
        return fail(root, BUILD_FAILED, tr('Сборка игры не удалась. Закройте игру, если она запущена, и повторите.',
                'Building the game failed. Close the game if it is running and try again.'))

    # ---- the button prompt tables (after the build: it does not need them, and a failure here costs only the prompts)
    if not a.no_prompts:
        make_prompt_icons(root, out, romfs)
    make_move_places(out, romfs)
    make_fonts(root, out)
    if a.far_houses is not None:
        make_far_houses(out, romfs, a.far_houses)

    # The unpacked NSPs are large and only the extraction needed them.
    if work.is_dir():
        for p in work.glob('*.unpacked.nsp'):
            try:
                p.unlink(missing_ok=True)
            except OSError as e:   # held by an antivirus scan: the game is built all the same
                print(f'prepare: could not remove {p.name}: {e}', file=sys.stderr)
    # The marker is written only after a successful build, so an old lumen.exe left in --out never counts as ready.
    version = root / 'VERSION'
    built_by = version.read_text(encoding='utf-8').strip() if version.is_file() else 'ready'
    (out / READY_MARKER).write_text(built_by + '\n', encoding='utf-8')
    print(f'prepare: ready in {out}')
    return OK


if __name__ == '__main__':
    sys.exit(main())
