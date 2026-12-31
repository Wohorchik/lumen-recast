"""The checks of rust/ (rust/README.md): format, lints and unit tests, then the repository's own C and C++ tests linked with
the Rust libraries in place of the files they answer for, then every parity program (rust/parity/run.py).

On Linux it uses the host's clang; with --llvm everything but the lints runs as Windows programs built by that llvm-mingw.
Needs no game files. Each step's own exit code decides; a failed step does not stop the later ones.

    python tools/ci/check_rust.py [--effort 0.1] [--seed 1] [--llvm DIR] [--run-with wine]
"""
import argparse
import os
import shlex
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import build_rust  # noqa: E402

RUST = ROOT / 'rust'
RUNTIME = ROOT / 'runtime'
LAUNCHER = ROOT / 'launcher-lumen'


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--effort', type=float, default=0.1, help='share of the parity programs\' usual inputs')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--llvm', type=Path, help='an llvm-mingw folder')
    ap.add_argument('--run-with', default='', help='starts the Windows programs, as wine')
    a = ap.parse_args()
    target = build_rust.WINDOWS if a.llvm else build_rust.LINUX
    failed, count = [], 0

    def step(name, *cmds, cwd=ROOT, env=None):
        nonlocal count
        count += 1
        start = time.monotonic()
        print(f'--- {name}', flush=True)
        code = 0
        for cmd in cmds:
            code = subprocess.run([str(c) for c in cmd], cwd=cwd, env={**os.environ, **(env or {})}).returncode
            if code:
                failed.append(name)
                break
        print(f'--- {name}: {f"FAILED (exit code {code})" if code else "ok"}, {time.monotonic() - start:.0f} s', flush=True)
        return not code

    cargo = ['--offline', '--locked', '--workspace', '--target', target]
    step('format', ['cargo', 'fmt', '--all', '--check'], cwd=RUST)
    step('lints', ['cargo', 'clippy', *cargo, '--all-targets', '--', '-D', 'warnings'], cwd=RUST)
    if not step('build', ['cargo', 'build', '--release', *cargo], cwd=RUST):
        sys.exit('check_rust: the Rust build failed')
    libs = RUST / 'target' / target / 'release'
    rt, launcher = libs / build_rust.RT_LIB, libs / build_rust.LAUNCHER_LIB

    ext = '.exe' if os.name == 'nt' else ''
    if a.llvm:
        cc, cxx = (a.llvm.resolve() / 'bin' / f'x86_64-w64-mingw32-{c}{ext}' for c in ('clang', 'clang++'))
        static = ['-static']
    else:
        cc, cxx = shutil.which('clang') or 'cc', shutil.which('clang++') or 'c++'
        static = []
    env = {}
    if a.llvm:   # the test programs link with llvm-mingw too; crt-static: libunwind goes in, no DLL to find
        env = {'CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_LINKER': str(cc),
               'CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_RUSTFLAGS': '-C target-feature=+crt-static',
               'CARGO_TARGET_DIR': str(RUST / 'target' / 'tests')}
        if a.run_with:
            env['CARGO_TARGET_X86_64_PC_WINDOWS_GNULLVM_RUNNER'] = a.run_with
    step('unit tests', ['cargo', 'test', *cargo], cwd=RUST, env=env)
    link = build_rust.LINK_LIBS[target]
    start = shlex.split(a.run_with)
    bridges = [LAUNCHER / b for b in build_rust.LAUNCHER_BRIDGES]
    with tempfile.TemporaryDirectory(prefix='check-rust-') as tmp:
        tmp = Path(tmp)
        # the one thing liblumen_rt.a calls back for that the test does not bring
        stubs = tmp / 'stubs.c'
        stubs.write_text('#include <stdio.h>\n#include <stdlib.h>\nvoid rt_fatal(const char *f, ...) { puts(f); exit(3); }\n')
        exe = tmp / 'input_actions_check.exe'
        step('tests/input_actions_check.c with the Rust input core',
             [cc, '-O2', '-Wall', *static, '-I', RUNTIME, ROOT / 'tests' / 'input_actions_check.c', stubs, rt, *link, '-o', exe],
             [*start, exe], cwd=tmp)
        if a.llvm:   # these tests are Windows programs
            exe = tmp / 'test_slots.exe'
            slots = [LAUNCHER / 'tests' / 'test_slots.cpp', LAUNCHER / 'slots' / 'slots.cpp', *bridges]
            step('launcher-lumen/tests/test_slots.cpp with the Rust save code',
                 [cxx, '-std=c++17', *static, *slots, launcher, *link, '-o', exe], [*start, exe], cwd=tmp)
            exe = tmp / 'test_input_bindings.exe'
            step('launcher-lumen/tests/test_input_bindings.cpp with the Rust input map',
                 [cxx, '-std=c++17', *static, '-Wall', '-I', RUNTIME, LAUNCHER / 'tests' / 'test_input_bindings.cpp',
                  LAUNCHER / 'input_bindings.cpp', LAUNCHER / 'ini.cpp', launcher, *link, '-o', exe], [*start, exe], cwd=tmp)
            step('no instructions above x86-64-v2 without a check',
                 [sys.executable, ROOT / 'tools' / 'check_isa.py', '--objdump', a.llvm / 'bin' / f'llvm-objdump{ext}', rt, launcher])
        else:
            step('tests/mod_install_test.py with the Rust installer', [sys.executable, ROOT / 'tests' / 'mod_install_test.py', cxx],
                 env={'LUMEN_RUST_LIB': str(launcher)})
        parity = [sys.executable, RUST / 'parity' / 'run.py', '--effort', a.effort, '--seed', a.seed]
        if a.llvm:
            parity += ['--llvm', a.llvm.resolve()]
        if a.run_with:
            parity += ['--run-with', a.run_with]
        step('parity', parity, cwd=tmp)
    print(f'check_rust: {count} steps, {len(failed)} failed' + (f': {"; ".join(failed)}' if failed else ''))
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
