"""Build and run tests/pipe_cache_check.c: a pipeline cache file the driver stopped reading is replaced at boot
(TOTK_PIPE_CACHE_CHECK), a working one is kept; also under the address sanitizer.

Usage: pipe_cache_check.py   (Linux, clang: gcc does not compile runtime/simd_fp.h; the Vulkan and VMA headers; no game files, no GPU)
"""
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    work = ROOT / 'build' / 'test' / 'pipe_cache'
    work.mkdir(parents=True, exist_ok=True)
    # what recomp/gen.py writes for a game, as far as the headers read it; the addresses are made up
    (work / 'layout.json').write_text(json.dumps([{'name': 'main', 'base': '0x7000000000', 'size': '0x4000'}]))
    (work / 'layout.h').write_text('#pragma once\n#define MOD_COUNT 1\n#define MOD_LIST(X) X(main, MAIN)\n'
                                   '#define MOD_MAIN_BASE 0x7000000000ull\n#define MOD_MAIN_SIZE 0x4000ull\n')
    failed = 0
    for name, flags in (('plain', []), ('address', ['-fsanitize=address,undefined'])):
        exe = work / f'pipe_cache_check_{name}'
        subprocess.check_call([os.environ.get('CC', 'clang'), '-std=gnu2x', '-g', '-O1', '-w', '-ffunction-sections',
                               '-fdata-sections', '-march=x86-64-v3', '-fno-strict-aliasing', *flags,
                               '-I', str(ROOT / 'runtime'), '-I', str(work),
                               str(ROOT / 'tests' / 'pipe_cache_check.c'), str(ROOT / 'runtime' / 'perf.c'), '-no-pie',
                               '-Wl,--gc-sections,--unresolved-symbols=ignore-all', '-lpthread', '-lm', '-lgcc_s', '-o', str(exe)])
        print(name, end=': ', flush=True)
        failed |= subprocess.run([str(exe)], cwd=work, timeout=120, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0')).returncode != 0
    return int(failed)


if __name__ == '__main__':
    sys.exit(main())
