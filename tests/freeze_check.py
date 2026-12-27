"""Build and run tests/freeze_check.c: the frozen regions of runtime/memory.c over a fake page table."""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def main():
    cc = next((c for c in (os.environ.get('CC'), 'clang') if c and shutil.which(c)), None)
    if not cc:
        raise SystemExit('no clang (set CC): the runtime headers use its builtins')
    work = ROOT / 'build' / 'test' / 'freeze'
    work.mkdir(parents=True, exist_ok=True)
    exe = work / 'freeze_check'
    # layout.h comes from a game build; memory.c needs two of its names, in parts dropped here.
    (work / 'layout.h').write_text('#pragma once\n#define MOD_COUNT 4\n#define MOD_MAIN_BASE 0x7000000000ull\n')
    # Sections are dropped so that the rest of memory.c, which this check never calls, needs no stubs.
    subprocess.check_call([cc, '-std=gnu11', '-O1', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
                           '-I', str(work), '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'freeze_check.c'), '-o', str(exe)])
    return subprocess.run([str(exe)]).returncode


if __name__ == '__main__':
    sys.exit(main())
