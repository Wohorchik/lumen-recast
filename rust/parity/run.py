"""Every parity program: the C and C++ code against the Rust that answers the same headers, on the same inputs.

    python rust/parity/run.py                      on this machine, a few minutes
    python rust/parity/run.py --effort 0.1         a tenth of the inputs (CI)
    python rust/parity/run.py --only restbl,saves
    python rust/parity/run.py --llvm DIR [--run-with wine]   as Windows programs, built with that llvm-mingw

A <name>_parity.c names its counterpart in its first line: `// PARITY old=<C files> rename=<functions> lib=<library>`; the
old functions get the prefix old_. The .py programs build themselves. Builds the Rust libraries first (--no-build: not).
"""
import argparse
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
RUST = HERE.parent
ROOT = RUST.parent
WIN_TARGET = 'x86_64-pc-windows-gnullvm'
# rounds at effort 1; the whole takes a few minutes
ROUNDS = {'restbl': 80000, 'png': 8000, 'astc': 100000, 'tables': 400000, 'audio': 30000, 'input': 60000,
          'savezip': 20000, 'mods': 20000, 'saves': 10000}
WIN_LIBS = '-lkernel32 -lntdll -luserenv -lws2_32 -ldbghelp -lsynchronization -luser32'
# what liblumen_rt.a calls back for; a parity program that defines one of them itself wins
STUBS = '''#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
__attribute__((weak)) void rt_fatal(const char *f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); exit(3); }
__attribute__((weak)) void rt_log(const char *f, ...) { (void)f; }
__attribute__((weak)) const char *cfg_get(const char *k) { (void)k; return 0; }
__attribute__((weak)) double cfg_double(const char *k) { (void)k; return 0; }
'''


def run(cmd, **kw):
    print('+', ' '.join(map(str, cmd))[:300], flush=True)
    return subprocess.run([str(c) for c in cmd], **kw).returncode


def c_program(source, a, tmp):
    """Compiles and links one <name>_parity.c; the path of the program, or None."""
    head = re.match(r'// PARITY old=(\S+) rename=(\S+) lib=(\S+)', source.read_text(encoding='utf-8'))
    if not head:
        sys.exit(f'{source.name}: no PARITY line')
    olds, names, lib = head.groups()
    flags = ['-O2', '-ffp-contract=off', '-Wall', '-Wno-unused-function', '-Wno-absolute-value',
             '-Wno-bitwise-instead-of-logical', '-I', ROOT / 'runtime']
    if not a.llvm:   # clang before 20 does not know the word "sha": the C side then hashes with its portable code
        flags.append('-D__builtin_cpu_supports(x)=0')
    objs = []
    for old in olds.split(','):
        src = ROOT / old
        text = src.read_text(encoding='utf-8')
        if '#include "tex.h"' in text:   # tex.h needs the Vulkan headers; the decoder needs two of its lines
            src = tmp / src.name
            src.write_text(text.replace('#include "tex.h"', '#include <stdbool.h>\n#include <stdint.h>'), encoding='utf-8')
        objs.append(tmp / f'{source.stem}-{Path(old).stem}.o')
        if run([a.cc, *flags, *(f'-D{n}=old_{n}' for n in names.split(',')), '-c', src, '-o', objs[-1]]):
            return None
    stubs = tmp / 'stubs.c'
    stubs.write_text(STUBS)
    exe = tmp / f'{source.stem}.exe'
    if run([a.cc, *flags, source, stubs, *objs, a.libs / f'lib{lib}.a', *a.link, '-lm', '-o', exe]):
        return None
    return exe


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('--effort', type=float, default=1.0)
    p.add_argument('--seed', type=int, default=1)
    p.add_argument('--only', default='')
    p.add_argument('--llvm', type=Path, help='an llvm-mingw folder: builds and runs Windows programs')
    p.add_argument('--run-with', default='', help='starts the programs, as wine')
    p.add_argument('--no-build', action='store_true')
    a = p.parse_args()
    cargo = ['cargo', 'build', '--release', '--offline', '--locked']
    if a.llvm:
        cargo += ['--target', WIN_TARGET]
        ext = '.exe' if os.name == 'nt' else ''
        a.cc, cxx = (str(a.llvm / 'bin' / f'x86_64-w64-mingw32-{c}{ext}') for c in ('clang', 'clang++'))
        a.libs, a.link, static = RUST / 'target' / WIN_TARGET / 'release', ['-static', *shlex.split(WIN_LIBS)], '-static'
    else:
        a.cc, cxx = shutil.which('clang') or 'cc', shutil.which('clang++') or 'c++'
        a.libs, a.link, static = RUST / 'target' / 'release', ['-lpthread', '-ldl'], ''
    if not a.no_build and run(cargo, cwd=RUST):
        sys.exit('run.py: the Rust build failed')
    only = {x for x in a.only.split(',') if x}
    if only - ROUNDS.keys():
        sys.exit(f'run.py: no such program: {", ".join(sorted(only - ROUNDS.keys()))}')
    failed, done = [], 0
    with tempfile.TemporaryDirectory(prefix='parity-') as t:
        tmp = Path(t)
        for name, rounds in ROUNDS.items():
            if only and name not in only:
                continue
            n, start = max(1, int(rounds * a.effort)), time.monotonic()
            print(f'=== {name}', flush=True)
            script = HERE / f'{name}_parity.py'
            if script.is_file():
                cmd = [sys.executable, script, n, a.seed, '--cxx', cxx, '--lib', a.libs / 'liblumen_launcher.a']
                if name == 'saves':
                    cmd += ['--out', tmp / 'saves', '--jobs', os.cpu_count() or 1]
                    if a.llvm:   # its fixed scenarios are thousands of file operations each, slow on Windows
                        cmd += ['--share', max(1, round(0.5 / a.effort))]
                else:
                    cmd += [f'--flags={static}', f'--link={" ".join(a.link)}']
                if a.run_with:
                    cmd += ['--run-with', a.run_with]
                code = run(cmd)
            else:
                exe = c_program(HERE / f'{name}_parity.c', a, tmp)
                code = run([*shlex.split(a.run_with), exe, n, a.seed], cwd=tmp) if exe else 1
            print(f'=== {name}: {"DIFFERENT or failed" if code else "same"}, {time.monotonic() - start:.0f} s', flush=True)
            done += 1
            if code:
                failed.append(name)
    print(f'parity: {done} programs, {len(failed)} failed' + (f': {", ".join(failed)}' if failed else ''))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
