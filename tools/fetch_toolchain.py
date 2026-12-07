"""Download a portable Windows build toolchain into the repository, without MSYS2 or any installer.

Writes, all under toolchain/ (ignored by git):

    toolchain/llvm-mingw/   clang and lld (llvm-mingw, the files tools/make_release.py build_llvm keeps)
    toolchain/deps-mingw/   include/, lib/ and bin/ of SDL3, Opus, libvpx, Vulkan, VMA and zstd: build_game.py's
                            default --deps (DEFAULT_DEPS)
    toolchain/ninja.exe

Every download is the pinned file of tools/make_release.py PINS, checked against its sha256, and is cached in
toolchain/release-dl/. Nothing is written outside the repository.

Then build with:  build_game.py --toolchain toolchain\\llvm-mingw --ninja toolchain\\ninja.exe ...

usage: fetch_toolchain.py
"""
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import make_release as mr  # noqa: E402

TC = mr.MAIN_ROOT / 'toolchain'


def main():
    tmp = TC / 'fetch-work'
    shutil.rmtree(tmp, ignore_errors=True)
    tmp.mkdir(parents=True)

    llvm = mr.build_llvm(tmp)                       # tmp/llvm
    mr.build_deps(tmp)                              # tmp/runtime/deps/{include,lib}
    deps = tmp / 'runtime' / 'deps'
    (deps / 'bin').mkdir(exist_ok=True)
    dll = mr.unpack('sdl3-dll') / 'SDL3.dll'
    if mr.sha256_file(dll) != mr.SDL3_DLL_SHA256:
        sys.exit(f'{dll}: not the pinned SDL3.dll')
    shutil.copy2(dll, deps / 'bin' / 'SDL3.dll')
    shutil.copy2(mr.unpack('opus') / 'ucrt64' / 'bin' / 'libopus-0.dll', deps / 'bin' / 'libopus-0.dll')

    for src, dst in ((llvm, TC / 'llvm-mingw'), (deps, TC / 'deps-mingw')):
        shutil.rmtree(dst, ignore_errors=True)
        shutil.move(str(src), str(dst))
    shutil.copy2(mr.unpack('ninja') / 'ninja.exe', TC / 'ninja.exe')
    shutil.rmtree(tmp, ignore_errors=True)
    print(f'toolchain ready: {TC / "llvm-mingw"}, {TC / "deps-mingw"}, {TC / "ninja.exe"}')


if __name__ == '__main__':
    main()
