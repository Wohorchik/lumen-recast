"""Build and run tests/za_timing_check.c: the Z-A frame timing arithmetic of runtime/za_timing.h (real-time step with
catch-up, timeline scaling, NPC gate result)."""
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
import shutil


def compiler():
    for c in (os.environ.get('CC'), 'clang', 'gcc', 'cc'):
        if c and shutil.which(c):
            return shutil.which(c)
    tc = ROOT.parent.parent / 'za-recomp' / 'toolchain' / 'llvm-mingw' / 'bin' / 'clang.exe'   # the dev checkout's toolchain
    if tc.exists():
        return str(tc)
    raise SystemExit('no C compiler (set CC)')


def main():
    work = ROOT / 'build' / 'test' / 'za_timing'
    work.mkdir(parents=True, exist_ok=True)
    exe = work / ('za_timing_check.exe' if os.name == 'nt' else 'za_timing_check')
    env = dict(os.environ)
    subprocess.check_call([compiler(), '-O1', '-Wall', '-I', str(ROOT / 'runtime'), str(ROOT / 'tests' / 'za_timing_check.c'),
                           '-o', str(exe), '-lm'], env=env)
    return subprocess.run([str(exe)], env=env).returncode


if __name__ == '__main__':
    sys.exit(main())
