"""Build hactool: toolchain/hactool/hactool.exe (SciresM/hactool at a pinned commit + tools/hactool/*.patch).

Fetches the pinned commit into toolchain/src/hactool, resets it (local changes and build output there are discarded),
applies portable.patch (MacNativeGames' Windows-relevant changes) and unicode.patch (ours), and builds a static exe
with MSYS2 UCRT64 gcc; mbedtls comes with hactool's tree. The exe and hactool's LICENSE go to toolchain/hactool, where
tools/extract.py and tools/make_release.py take them. Run with .venv. On Linux: the system's cc and make build
toolchain/hactool/hactool (unicode.patch only adds a Windows manifest, under EXEEXT .exe).

  python tools/build_hactool.py [--src DIR] [--out DIR]

Windows without MSYS2: --toolchain <toolchain/llvm-mingw> (tools/fetch_toolchain.py) skips make and compiles the
C files of hactool and its bundled mbedtls directly with that clang. The file lists are read from hactool's Makefile
and mbedtls/library/Makefile, so they follow the pinned commit. Flags: -O2 -std=gnu11, static, plus the defines the
Makefile adds. --direct does the same with --cc/--ar on any system (the Linux check of that path).
"""

import argparse
import concurrent.futures
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
URL = 'https://github.com/SciresM/hactool.git'
COMMIT = '1d64a83450e025622f3468c28fc4164dad2c5ef6'
PATCHES = [ROOT / 'tools' / 'hactool' / n for n in ('portable.patch', 'unicode.patch', 'mbedtls-asm-clobbers.patch')]
WIN = os.name == 'nt'
MSYS_BASH = Path(r'C:\msys64\usr\bin\bash.exe')
EXE = 'hactool.exe' if WIN else 'hactool'
CONFIG_MK = ('CC = gcc\nEXEEXT = .exe\nCFLAGS = -O2 -Wall -Wextra -pedantic -std=gnu11\n'
             'LDFLAGS = -lmbedtls -lmbedx509 -lmbedcrypto -static\n') if WIN else \
            ('CC = cc\nEXEEXT =\nCFLAGS = -O2 -Wall -Wextra -pedantic -std=gnu11\n'
             'LDFLAGS = -lmbedtls -lmbedx509 -lmbedcrypto\n')


def git(src, *args):
    subprocess.run(['git', '-C', str(src), *args], check=True)


def makefile_objects(text, start, sep):
    """The object names after `sep` on the first Makefile line that starts with `start` (continuations joined)."""
    for line in re.sub(r'\\\r?\n', ' ', text).splitlines():
        if line.startswith(start):
            return re.findall(r'[\w.-]+\.o\b', line.split(sep, 1)[1])
    raise ValueError(f'no {start!r} line in the Makefile')


def source_lists(src):
    """(hactool C files, mbedtls library C files {library name: [files]}) read from the Makefiles of the checkout,
    as paths relative to src. Resource objects (.res.o) are left out: they are not C."""
    top = (src / 'Makefile').read_text(encoding='utf-8')
    lib = (src / 'mbedtls' / 'library' / 'Makefile').read_text(encoding='utf-8')
    hactool = [o for o in makefile_objects(top, 'hactool$(EXEEXT):', ':') if not o.endswith('.res.o')]
    libs = {name: [f'mbedtls/library/{o[:-2]}.c' for o in makefile_objects(lib, f'OBJS_{part}=', '=')]
            for name, part in (('mbedtls', 'TLS'), ('mbedx509', 'X509'), ('mbedcrypto', 'CRYPTO'))}
    return [f'{o[:-2]}.c' for o in hactool], libs


def makefile_defines(src):
    """The -D flags the top Makefile adds to CFLAGS."""
    for line in (src / 'Makefile').read_text(encoding='utf-8').splitlines():
        if line.startswith('CFLAGS +='):
            return re.findall(r'-D\S+', line)
    return []


def direct_build(src, cc, ar, windres, exe, jobs):
    """Builds src/exe without make: every C file with cc, the mbedtls libraries with ar, a static link. windres: the
    resource compiler (the UTF-8 manifest of unicode.patch) or None. Raises SystemExit with the compiler output."""
    sources, libs = source_lists(src)
    flags = ['-O2', '-std=gnu11', '-w', '-I', 'mbedtls/include', *makefile_defines(src)]
    obj = src / 'obj'
    obj.mkdir(exist_ok=True)

    def run(command):
        r = subprocess.run(command, cwd=src, capture_output=True, text=True)
        if r.returncode:
            sys.exit(f'{" ".join(map(str, command[:1]))} failed on {" ".join(map(str, command[1:]))}:\n'
                     f'{(r.stdout + r.stderr)[-3000:]}')

    def compile_one(source):
        target = f'obj/{source.replace("/", "_")[:-2]}.o'
        run([*cc, *flags, '-c', source, '-o', target])
        return target
    with concurrent.futures.ThreadPoolExecutor(jobs) as pool:
        hactool_objs = list(pool.map(compile_one, sources))
        lib_objs = {name: list(pool.map(compile_one, files)) for name, files in libs.items()}
    for name, objs in lib_objs.items():
        archive = f'obj/lib{name}.a'
        (src / archive).unlink(missing_ok=True)
        run([*ar, 'rcs', archive, *objs])
    if windres:
        run([*windres, '-O', 'coff', 'hactool.rc', '-o', 'obj/hactool.res.o'])
        hactool_objs.append('obj/hactool.res.o')
    run([*cc, '-o', exe, *hactool_objs, '-L', 'obj', '-lmbedtls', '-lmbedx509', '-lmbedcrypto', '-static'])


def mingw_tools(toolchain):
    """(cc, ar, windres) command lists of an llvm-mingw directory."""
    bin_dir = Path(toolchain) / 'bin'
    suffix = '.exe' if WIN else ''

    def tool(*names):
        for n in names:
            if (bin_dir / f'{n}{suffix}').is_file():
                return [str(bin_dir / f'{n}{suffix}')]
        sys.exit(f'none of {", ".join(names)} in {bin_dir}: is --toolchain an llvm-mingw directory?')
    return (tool('x86_64-w64-mingw32-clang', 'clang'), tool('llvm-ar'),
            tool('x86_64-w64-mingw32-windres', 'llvm-windres'))


def fetch(src):
    """src holds COMMIT with no local changes or untracked files."""
    if not (src / '.git').is_dir():
        src.mkdir(parents=True, exist_ok=True)
        git(src, 'init', '-q')
        git(src, 'remote', 'add', 'origin', URL)
    head = subprocess.run(['git', '-C', str(src), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    if head != COMMIT:
        git(src, 'fetch', '-q', '--depth', '1', 'origin', COMMIT)
    git(src, 'checkout', '-q', '-f', COMMIT)
    git(src, 'clean', '-q', '-fdx')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--src', type=Path, default=ROOT / 'toolchain' / 'src' / 'hactool', help='source checkout')
    ap.add_argument('--out', type=Path, default=ROOT / 'toolchain' / 'hactool', help='where hactool(.exe) goes')
    ap.add_argument('--cc', help='Linux: the C compiler command for hactool and its bundled mbedtls, for example '
                                 '"clang --sysroot=DIR" (tools/make_release_linux.py); default cc')
    ap.add_argument('--toolchain', type=Path, help='Windows: an llvm-mingw directory; builds without MSYS2 or make')
    ap.add_argument('--direct', action='store_true', help='build without make using --cc and --ar (any system)')
    ap.add_argument('--ar', default='ar', help='with --direct: the archiver command (default ar)')
    args = ap.parse_args()
    direct = args.direct or args.toolchain
    if direct:
        if args.toolchain:
            cc, ar, windres = mingw_tools(args.toolchain)
        else:
            cc, ar, windres = (args.cc or 'cc').split(), args.ar.split(), None
    elif WIN and not MSYS_BASH.is_file():
        sys.exit(f'{MSYS_BASH} not found: install MSYS2 with the UCRT64 gcc and make (docs/building.md)')
    elif not WIN and not (shutil.which('make') and (args.cc or shutil.which('cc'))):
        sys.exit('make and cc not found: install a C compiler and make (docs/building.md)')
    src, out = args.src.resolve(), args.out.resolve()

    fetch(src)
    for p in PATCHES:
        git(src, 'apply', '--whitespace=nowarn', str(p))
    config = CONFIG_MK.replace('CC = cc\n', f'CC = {args.cc}\n') if args.cc else CONFIG_MK
    (src / 'config.mk').write_text(config, encoding='utf-8', newline='\n')

    jobs = f'-j{os.cpu_count() or 4}'
    if direct:
        direct_build(src, cc, ar, windres, EXE, os.cpu_count() or 4)
        r = subprocess.CompletedProcess([], 0, '', '')
    elif WIN:
        env = dict(os.environ, MSYSTEM='UCRT64', CHERE_INVOKING='1')
        r = subprocess.run([str(MSYS_BASH), '-lc', f'make {jobs}'], cwd=src, env=env, capture_output=True, text=True)
    else:
        r = subprocess.run(['make', jobs, *([f'CC={args.cc}'] if args.cc else [])], cwd=src, capture_output=True,
                           text=True)   # CC= on the command line: the bundled mbedtls's own make reads it too
    (src / 'build.log').write_text(r.stdout + r.stderr, encoding='utf-8')
    if r.returncode:
        sys.exit(f'make failed ({r.returncode}); log: {src / "build.log"}')

    out.mkdir(parents=True, exist_ok=True)
    shutil.copy2(src / EXE, out / EXE)
    shutil.copy2(src / 'LICENSE', out / 'LICENSE')
    # hactool reads ~/.switch/prod.keys before it prints the banner and exits on a malformed key there, so the check
    # runs with an empty home: it tests the binary, not the builder's keys.
    with tempfile.TemporaryDirectory() as home:
        env = dict(os.environ, HOME=home, USERPROFILE=home)
        banner = subprocess.run([str(out / EXE)], capture_output=True, text=True, env=env)
    if 'hactool (c) SciresM' not in banner.stdout + banner.stderr:
        sys.exit(f'{out / EXE} does not start')
    print(f'{out / EXE}: {COMMIT[:7]} + {", ".join(p.name for p in PATCHES)}')


if __name__ == '__main__':
    main()
