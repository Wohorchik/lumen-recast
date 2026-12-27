"""Build and run tests/compute_build_check.c: a compute pipeline build with and without TOTK_COMPUTE_UNLOCKED (one build
per shader, a failed build, lookups and the exit save meanwhile) and the "stall:" log lines, also under the sanitizers.

Usage: compute_build_check.py   (Linux, clang: gcc does not compile runtime/simd_fp.h; the Vulkan and VMA headers; no game files, no GPU)
"""
import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    work = ROOT / 'build' / 'test' / 'compute_build'
    work.mkdir(parents=True, exist_ok=True)
    # what recomp/gen.py writes for a game, as far as the headers read it; the addresses are made up
    (work / 'layout.json').write_text(json.dumps([{'name': 'main', 'base': '0x7000000000', 'size': '0x4000'}]))
    (work / 'layout.h').write_text('#pragma once\n#define MOD_COUNT 1\n#define MOD_LIST(X) X(main, MAIN)\n'
                                   '#define MOD_MAIN_BASE 0x7000000000ull\n#define MOD_MAIN_SIZE 0x4000ull\n')
    failed = 0
    for name, flags in (('plain', []), ('thread', ['-fsanitize=thread']), ('address', ['-fsanitize=address,undefined'])):
        exe = work / f'compute_build_check_{name}'
        subprocess.check_call([os.environ.get('CC', 'clang'), '-std=gnu2x', '-g', '-O1', '-w', '-ffunction-sections',
                               '-fdata-sections', '-march=x86-64-v3', '-fno-strict-aliasing', *flags,
                               '-I', str(ROOT / 'runtime'), '-I', str(work),
                               str(ROOT / 'tests' / 'compute_build_check.c'), str(ROOT / 'runtime' / 'perf.c'), '-no-pie',
                               '-Wl,--gc-sections,--unresolved-symbols=ignore-all', '-lpthread', '-lm', '-lgcc_s', '-o', str(exe)])
        for unlocked in '01':
            print(name, end=': ', flush=True)
            failed |= subprocess.run([str(exe), unlocked], cwd=work, timeout=120).returncode != 0
    return int(failed)


if __name__ == '__main__':
    sys.exit(main())
