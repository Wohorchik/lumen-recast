"""Build the Rust libraries of rust/ (rust/README.md): liblumen_rt.a for the game, liblumen_launcher.a for the launcher.

tools/build_game.py --rust, tools/make_release.py --rust and tools/ci/ call build(); without that switch nothing here
runs and no Rust is needed. The compiler is the one rust/rust-toolchain.toml pins: rustup fetches it on first use. The
workspace has no outside crates, so the build reads nothing from the network (--offline --locked).

    python tools/build_rust.py [--target TRIPLE] [--out DIR]
"""
import argparse
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
RUST = ROOT / 'rust'
WINDOWS = 'x86_64-pc-windows-gnullvm'   # the ABI and C runtime (UCRT) of llvm-mingw and MSYS2 UCRT64 clang
LINUX = 'x86_64-unknown-linux-gnu'
RT_LIB = 'liblumen_rt.a'
LAUNCHER_LIB = 'liblumen_launcher.a'

# runtime/ sources whose functions liblumen_rt.a answers. The headers stay the contract.
RUNTIME_SOURCES = {'audio_effects.c', 'audio_reverb.c', 'input_actions.c', 'input_map.c', 'png_write.c', 'restbl.c',
                   'sha256.c', 'tex_astc.c', 'trpfd_merge.c'}
# launcher-lumen/ sources (and runtime/input_map.c) that liblumen_launcher.a answers through LAUNCHER_BRIDGES
LAUNCHER_SOURCES = {'mods/mod_install.cpp', 'mods/mod_zip.cpp', 'slots/save_fs.cpp', 'slots/save_importer.cpp',
                    'slots/save_tx.cpp', 'slots/za_check.cpp', 'slots/zip.cpp', '../runtime/input_map.c'}
LAUNCHER_BRIDGES = ['rust/mods_rs.cpp', 'rust/save_fs_rs.cpp', 'rust/save_importer_rs.cpp', 'rust/save_tx_rs.cpp',
                    'rust/za_check_rs.cpp', 'rust/zip_rs.cpp']
# What the Rust standard library needs from the system (rustc --print native-static-libs)
LINK_LIBS = {WINDOWS: ['-lkernel32', '-lntdll', '-luserenv', '-lws2_32', '-ldbghelp', '-lsynchronization', '-luser32'],
             LINUX: ['-lpthread', '-ldl', '-lm']}


def host_target():
    return WINDOWS if os.name == 'nt' else LINUX


def pinned():
    return re.search(r'^channel = "([^"]+)"', (RUST / 'rust-toolchain.toml').read_text(encoding='utf-8'), re.M).group(1)


def run(cmd, env=None, **kw):
    try:
        return subprocess.run(cmd, cwd=RUST, env={**os.environ, **(env or {})}, **kw)
    except FileNotFoundError:
        sys.exit(f'build_rust: no {cmd[0]} on PATH: install rustup (https://rustup.rs); it fetches Rust {pinned()} itself')


def check_version():
    """Another compiler gives other bytes and may miss the target: only the pinned one builds. Standalone installations
    do not read rust-toolchain.toml, so the version is looked at."""
    r = run(['rustc', '--version'], capture_output=True, text=True)
    if r.returncode:
        sys.exit(f'build_rust: rustc does not run: {r.stderr.strip()[:500]}')
    if r.stdout.split()[1] != pinned():
        sys.exit(f'build_rust: {r.stdout.strip()}, but rust/rust-toolchain.toml pins {pinned()}')


def sysroot():
    """The compiler's own folder; its share/doc/rust holds the licence texts of the standard library."""
    r = run(['rustc', '--print', 'sysroot'], capture_output=True, text=True, check=True)
    return Path(r.stdout.strip())


def build(out, target=None):
    """Builds both libraries for target (default: this system) with out as cargo's folder; the folder they are in."""
    target = target or host_target()
    check_version()
    # panic messages name source files: none of them may name a folder of the builder's PC
    # CARGO_ENCODED_RUSTFLAGS goes before RUSTFLAGS and every cargo config, so a developer's own target-cpu=native stays
    # out; \x1f is its separator.
    flags = [f'--remap-path-prefix={ROOT}=lumen']
    r = run(['cargo', 'build', '--release', '--offline', '--locked', '--target', target, '--target-dir', str(Path(out).resolve())],
            env={'CARGO_ENCODED_RUSTFLAGS': '\x1f'.join(flags)})
    if r.returncode:
        sys.exit(r.returncode)
    return Path(out).resolve() / target / 'release'


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--target', default=host_target())
    ap.add_argument('--out', type=Path, default=ROOT / 'build' / 'rust')
    a = ap.parse_args()
    libs = build(a.out, a.target)
    for name in (RT_LIB, LAUNCHER_LIB):
        print(f'{libs / name}: {(libs / name).stat().st_size / 2**20:.1f} MiB')


if __name__ == '__main__':
    main()
