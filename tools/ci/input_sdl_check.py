"""Build and run tests/input_sdl_virtual_check.c (runtime/input_gamepad_sdl.c on SDL virtual gamepads) against the
pinned SDL3 the release ships, with the pinned llvm-mingw that tools/ci/build_launcher.py unpacked. No controller and
no game data. Windows only.
Usage: python tools/ci/input_sdl_check.py [ci-launcher dir]   (default build/ci-launcher)
"""
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
import make_release as release  # noqa: E402

out = Path(sys.argv[1] if len(sys.argv) > 1 else 'build/ci-launcher').resolve()
cc = out / 'llvm' / 'bin' / 'x86_64-w64-mingw32-clang.exe'
sdl = release.unpack('sdl3-devel') / f'SDL3-{release.SDL_VERSION}' / 'x86_64-w64-mingw32'
dll = release.unpack('sdl3-dll') / 'SDL3.dll'
work = out / 'input-sdl-check'
work.mkdir(parents=True, exist_ok=True)
shutil.copy2(dll, work / 'SDL3.dll')   # next to the test, as next to lumen.exe
exe = work / 'input_sdl_virtual_check.exe'
subprocess.run([str(cc), '-O2', '-Wall', '-I', str(ROOT / 'runtime'), '-I', str(sdl / 'include'),
                str(ROOT / 'tests' / 'input_sdl_virtual_check.c'), str(ROOT / 'runtime' / 'input_gamepad_sdl.c'),
                '-L', str(sdl / 'lib'), '-lSDL3', '-o', str(exe)], check=True)
sys.exit(subprocess.run([str(exe)], cwd=work, env=dict(os.environ, SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS='1')).returncode)
