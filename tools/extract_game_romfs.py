"""RomFS of a game other than TotK: <out>/romfs.bin and <out>/index.json, the pair runtime/romfs.c and
tools/romfs_index.py read (build_game.py --romfs).

usage: extract_game_romfs.py --game za --base <base.nsp> [--update <update.nsp>] --keys <prod.keys>
                             --hactool <hactool.exe> --out <dir>

With --update the update's BKTR section is merged onto the base with hactool (tools/extract.merge_update_romfs, which
writes the title keys it needs to a private temporary file and deletes it). Without it the base game's own RomFS is
read (the vendored extract_romfs.py). Both go through the Program NCA of any title: tools/za_recon.py
any_title_program_nca replaces the TotK-only choice. Nothing is compared with expected hashes: the RomFS size and
sha256 are printed, to be added to games/<game>/expected-<version>.json. Key values are never printed.

NSZ files are not read here: unpack them first (tools/za_recon.py does, under .venv-py314).
Runs under .venv-py314 or any Python 3.12+ with cryptography.
"""
import argparse
import json
import shutil
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import extract  # noqa: E402  (puts tools/vendor/macnativegames on the path)
from za_recon import any_title_program_nca  # noqa: E402

GAMES = {'za': 'Pokemon Legends: Z-A'}
MARGIN = 1 << 30   # free space beyond what the merge needs by size, for logs and the hactool output buffers


def merge_extra_space(base_nca_size):
    """Free bytes merge_update_romfs needs beyond the two Program NCAs: the merged RomFS is about as large as the
    base Program NCA, plus a margin. (extract.py's own 18 GiB is TotK's figure.)"""
    return base_nca_size + MARGIN


def base_only(base, keys, staging, work):
    """Base game RomFS into staging, through the vendored extract_exefs (for the manifest) and extract_romfs."""
    import extract_exefs
    import extract_romfs
    saved = sys.argv, extract_exefs.program_nca, extract_romfs.program_nca
    extract_exefs.program_nca = extract_romfs.program_nca = any_title_program_nca
    try:
        sys.argv = ['extract_exefs.py', str(base), '--keys', str(keys), '--output', str(work / 'exefs')]
        extract_exefs.main()
        sys.argv = ['extract_romfs.py', '--keys', str(keys), '--manifest', str(work / 'extraction-manifest.json'),
                    '--output', str(staging)]
        extract_romfs.main()
    finally:
        sys.argv, extract_exefs.program_nca, extract_romfs.program_nca = saved


def parse_args(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True, choices=sorted(GAMES))
    ap.add_argument('--base', required=True, type=Path)
    ap.add_argument('--update', type=Path)
    ap.add_argument('--keys', required=True, type=Path)
    ap.add_argument('--hactool', type=Path, help='required with --update')
    ap.add_argument('--out', required=True, type=Path)
    args = ap.parse_args(argv)
    if args.update and not args.hactool:
        ap.error('--update needs --hactool')
    for name in ('base', 'update', 'keys', 'hactool'):
        path = getattr(args, name)
        if path is not None and not path.is_file():
            ap.error(f'--{name} {path} is not a file')
    if args.out.exists() and any(args.out.iterdir()):
        ap.error(f'{args.out} exists and is not empty')
    return args


def main(argv=None):
    args = parse_args(argv)
    out = args.out.resolve()
    staging = out.with_name(out.name + '.partial')
    logs = out.with_name(out.name + '-logs')
    work = out.with_name(out.name + '.work')
    for d in (staging, work):
        if d.exists():
            shutil.rmtree(d)
    logs.mkdir(parents=True, exist_ok=True)
    out.parent.mkdir(parents=True, exist_ok=True)
    try:
        if args.update:
            extract.say(f'{GAMES[args.game]}: base + update RomFS')
            _, inputs = extract.program_ncas(args.base, args.update, args.keys, any_title_program_nca)
            extract.merge_update_romfs(args.base, args.update, args.keys, args.hactool, staging, logs,
                                       select=any_title_program_nca, extra_space=merge_extra_space(inputs[0][1]['size']))
        else:
            extract.say(f'{GAMES[args.game]}: base game RomFS only')
            work.mkdir()
            base_only(args.base, args.keys, staging, work)
        if out.exists():
            out.rmdir()
        staging.rename(out)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    report = json.loads((out / 'index.json').read_text())
    print(f'romfs_size: {report["romfs_size"]}')
    print(f'romfs_sha256: {report["romfs_sha256"]}')
    print(f'files: {len(report["files"])}')
    print(f'written: {out / "romfs.bin"} and {out / "index.json"}')


if __name__ == '__main__':
    main()
