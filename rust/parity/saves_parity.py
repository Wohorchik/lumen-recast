"""Builds saves_parity.cpp against the old C++ sources (renamed) and the Rust library, and runs it.

    python rust/parity/saves_parity.py [rounds] [seed] [--part NAME] [--jobs N] [--share N] [--lib FILE] [--out DIR] [--no-build]
        [--cxx clang++] [--run-with PROGRAM]

--lib is liblumen_launcher.a of the same target as --cxx (cargo rustc -p lumen-launcher --crate-type staticlib). For
Windows from Linux: --cxx x86_64-w64-mingw32-clang++ --run-with wine.
"""
import argparse
import re
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'rust' / 'parity' / 'saves_parity.cpp'
WINDOWS_LIBS = ['kernel32', 'ntdll', 'userenv', 'ws2_32', 'dbghelp', 'synchronization', 'user32']


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('rounds', nargs='?', type=int, default=2000)
    p.add_argument('seed', nargs='?', type=int, default=1)
    p.add_argument('--part', default='')
    p.add_argument('--jobs', type=int, default=1, help='processes that share the scenarios out')
    p.add_argument('--share', type=int, default=1, help='runs one scenario in N, which ones depends on the seed')
    p.add_argument('--cxx', default='clang++')
    p.add_argument('--run-with', default='')
    p.add_argument('--lib', type=Path, default=ROOT / 'rust' / 'target' / 'release' / 'liblumen_launcher.a')
    p.add_argument('--out', type=Path, default=ROOT / 'build' / 'saves-parity')
    p.add_argument('--no-build', action='store_true', help='run what the last call built in --out')
    a = p.parse_args()
    out = a.out.resolve()
    out.mkdir(parents=True, exist_ok=True)

    windows = 'mingw' in a.cxx or sys.platform == 'win32'
    program = out / ('saves_parity.exe' if windows else 'saves_parity')
    if not a.no_build:
        first = SOURCE.read_text(encoding='utf-8').splitlines()[0]
        given = dict(re.findall(r'(\w+)=(\S+)', first))
        rename = [f'-D{n}=old_{n}' for n in given['rename'].split(',')]
        flags = [a.cxx, '-std=c++17', '-O1', '-Wall', '-Wextra']
        jobs = [(ROOT / f, out / f'old_{Path(f).stem}.o', rename) for f in given['old'].split(',')]
        jobs += [(ROOT / f, out / f'{Path(f).stem}.o', []) for f in given['new'].split(',')]
        jobs += [(SOURCE, out / 'saves_parity.o', [])]
        with ThreadPoolExecutor() as pool:
            list(pool.map(lambda j: subprocess.run([*flags, *j[2], '-c', j[0], '-o', j[1]], check=True), jobs))
        libs = ['-static', *(f'-l{n}' for n in WINDOWS_LIBS)] if windows else ['-lpthread', '-ldl']
        subprocess.run([a.cxx, *(j[1] for j in jobs), a.lib, *libs, '-o', program], check=True)

    def run(k):
        folder = out / f'run-{k}'
        folder.mkdir(exist_ok=True)
        args = [program, str(a.rounds), str(a.seed), a.part, f'{a.seed % a.share * a.jobs + k}/{a.jobs * a.share}']
        r = subprocess.run([*a.run_with.split(), *args], cwd=folder, capture_output=True)
        return r.returncode, r.stdout.decode('utf-8', 'replace') + r.stderr.decode('utf-8', 'replace')

    with ThreadPoolExecutor(a.jobs) as pool:
        results = list(pool.map(run, range(a.jobs)))
    bad = [r for r in results if r[0]]
    if bad:
        print(bad[0][1], end='')
        return 1
    lines = zip(*(r[1].splitlines() for r in results))   # the same lines from each, with counts to add up
    for same in lines:
        if same[0].endswith('rounds'):
            continue
        counts = iter([sum(map(int, n)) for n in zip(*(re.findall(r'\d+', line) for line in same))])
        print(re.sub(r'\d+', lambda _: str(next(counts)), same[0]))
    return 0


if __name__ == '__main__':
    sys.exit(main())
