"""Compile every file of runtime/ with the release's compiler, flags and headers and link it into a lumen.exe that holds
no game code, then run its checks that need neither the game nor a GPU.

The generated C a real build needs is replaced by a made-up one: a layout of two modules, one empty function in each and
the fps60 patch switch. The addresses are arbitrary and nothing comes from a game. The result starts no game; it shows
that the runtime compiles, that every runtime symbol resolves, and that the checks below pass.

Downloads only what make_release.py pins (sha256). Needs Python 3.14 (tarfile reads the .zst packages). Windows only.
Usage: python tools/ci/build_runtime.py [out-dir] [--rust]   (default build/ci-runtime; --rust as in build_game.py)
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import make_release as release  # noqa: E402

MODULES = [('main', 0x7000000000), ('sdk', 0x7000200000)]   # name, base; recomp/layout.py puts bases 2 MiB apart
SIZE = 0x4000
# --probe-kernel starts the game's modules, --probe-astc needs a GPU, --probe-window a desktop
CHECKS = ['--selftest', '--probe-cfg', '--probe-mods', '--probe-playtime', '--probe-save',
          '--probe-gfx-abi', '--probe-nvn',
          '--probe-nvn-tex']


def write_made_up_game(gen):
    """What recomp/gen.py writes for a real game, as far as build_game.py and runtime/ read it."""
    shutil.rmtree(gen, ignore_errors=True)
    gen.mkdir(parents=True)
    (gen / 'layout.json').write_text(json.dumps([{'name': n, 'base': hex(b), 'size': hex(SIZE)} for n, b in MODULES]))
    lines = ['#pragma once', f'#define MOD_COUNT {len(MODULES)}',
             '#define MOD_LIST(X) ' + ' '.join(f'X({n}, {n.upper()})' for n, _ in MODULES)]
    for n, b in MODULES:
        lines += [f'#define MOD_{n.upper()}_BASE {b:#x}ull', f'#define MOD_{n.upper()}_SIZE {SIZE:#x}ull']
    (gen / 'layout.h').write_text('\n'.join(lines) + '\n')
    # one set, as recomp/patches-v202.txt has: the set-dependent half of runtime/patches.c compiles too
    (gen / 'patches.h').write_text('#pragma once\n#define RT_PATCH_COUNT 1\n'
                                   f'#define RT_PATCH_PAGE {MODULES[0][1] + SIZE:#x}ull\n'
                                   '#define RT_PATCH_SETS(X) X(0, fps60, "TOTK_FPS60", 1)\n')
    for n, b in MODULES:
        (gen / n).mkdir()
        (gen / n / 'manifest.json').write_text('{"chunks": []}')
        (gen / n / f'{n}_table.c').write_text(
            f'#include "cpu.h"\nvoid f_{b:x}(Cpu *c) {{ (void)c; }}\nconst uint64_t {n}_fn_addrs[] = {{{b:#x}ull}};\n'
            f'const GuestFn {n}_fn_ptrs[] = {{f_{b:x}}};\nconst uint64_t {n}_fn_count = 1;\n')
    (gen / 'expected.json').write_text(json.dumps({'exefs_sha256': {n: '0' * 64 for n, _ in MODULES}}))


def write_made_up_exefs(exefs):
    """exefs/main as an NSO header without a program: --probe-mods compares patch files with the build id in it."""
    exefs.mkdir(parents=True, exist_ok=True)
    (exefs / 'main').write_bytes(b'NSO0' + bytes(0x3C) + b'\xCC' * 32)


def build(out, name, *options):
    subprocess.run([sys.executable, str(ROOT / 'tools' / 'build_game.py'), '--game', 'za', '--version', 'v202',
                    '--toolchain', str(out / 'llvm'), '--deps', str(out / 'runtime' / 'deps'),
                    '--ninja', str(release.unpack('ninja') / 'ninja.exe'), '--gen', str(out / 'gen'),
                    '--expected', str(out / 'gen' / 'expected.json'), '--no-romfs', '--out', str(out / name), *options],
                   check=True)


def check(out, name='v3', modes=CHECKS):
    """Run lumen.exe --selftest and the probes that need neither the game nor a GPU."""
    build_dir = out / name
    shutil.copy2(release.unpack('sdl3-dll') / 'SDL3.dll', build_dir)
    shutil.copy2(release.unpack('opus') / 'ucrt64' / 'bin' / 'libopus-0.dll', build_dir)
    # a PC has the Vulkan loader from its GPU driver, a CI runner has no driver
    for dll in (release.unpack('vulkan-loader') / 'ucrt64' / 'bin').glob('*vulkan-1.dll'):
        shutil.copy2(dll, build_dir)
    write_made_up_exefs(out / 'gen' / 'exefs')
    failed = []
    for mode in modes:
        print(f'--- lumen.exe {mode}', flush=True)
        r = subprocess.run([str(build_dir / 'lumen.exe'), '--exefs', str(out / 'gen' / 'exefs'), mode], cwd=build_dir,
                           timeout=300)
        if r.returncode:
            failed.append(f'{mode} (exit code {r.returncode:#x})')
    if failed:
        sys.exit('build_runtime: failed: ' + ', '.join(failed))


def main():
    rust = ['--rust'] if '--rust' in sys.argv else []
    args = [a for a in sys.argv[1:] if a != '--rust']
    out = Path(args[0] if args else 'build/ci-runtime').resolve()
    out.mkdir(parents=True, exist_ok=True)
    release.build_llvm(out)
    release.build_deps(out)
    write_made_up_game(out / 'gen')
    build(out, 'v3', '--probes', *rust)
    # the second library of the release, for CPUs without AVX2: other code in runtime/fma.c, and check_isa.py runs on it
    build(out, 'v2', '--cpu', 'v2', '--make-runtime-lib' if rust else '--compile-only', *rust)
    check(out)
    if rust:   # what an install does with such a release: link the two libraries, no Rust compiler needed
        build(out, 'v2-install', '--cpu', 'v2', '--runtime-lib', str(out / 'v2' / 'libtotkrt.a'))
        check(out, 'v2-install', ['--selftest'])
    print('build_runtime: ok')


if __name__ == '__main__':
    main()
