"""Build and run tests/fg_camera_check.c: the camera frame generation takes out of Z-A's view-projection
(runtime/fg_camera.h): projection, near, far, field of view, view matrix and the two reprojections.

Usage: fg_camera_check.py
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MSYS_BIN = Path(r'C:\msys64\ucrt64\bin')


def compiler():
    """CC, else MSYS2's clang on Windows, else clang or cc from PATH (no Unicorn/capstone needed, unlike tests/diff)."""
    if os.environ.get('CC'):
        return os.environ['CC']
    if os.name == 'nt' and (MSYS_BIN / 'clang.exe').exists():
        return str(MSYS_BIN / 'clang.exe')
    return shutil.which('clang') or shutil.which('cc') or 'cc'


def main():
    work = ROOT / "build" / "test" / "fg_camera"
    work.mkdir(parents=True, exist_ok=True)
    exe = work / ('fg_camera_check.exe' if os.name == 'nt' else 'fg_camera_check')
    env = dict(os.environ)
    if os.name == 'nt' and MSYS_BIN.exists():
        env['PATH'] = str(MSYS_BIN) + os.pathsep + env.get('PATH', '')
    for opt in ('-O0', '-O1'):
        subprocess.check_call([compiler(), opt, '-std=c11', '-D_DEFAULT_SOURCE', '-Wall', '-Werror', '-I', str(ROOT / 'runtime'),
                               str(ROOT / 'tests' / 'fg_camera_check.c'), '-o', str(exe), '-lm'], env=env)
        print(opt, end=': ', flush=True)
        if subprocess.run([str(exe)], env=env).returncode:
            return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
