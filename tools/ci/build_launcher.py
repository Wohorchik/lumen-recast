"""Build LumenRecast.exe with the same code the release uses (make_release.build_llvm / build_lumen).

Downloads only the pinned, hash-checked llvm-mingw compiler; needs no game files. Windows only.
Usage: python tools/ci/build_launcher.py [out-dir] [--rust]   (default build/ci-launcher; --rust as in make_release.py)
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import make_release as release  # noqa: E402

rust = '--rust' in sys.argv
args = [a for a in sys.argv[1:] if a != '--rust']
out = Path(args[0] if args else 'build/ci-launcher').resolve()
out.mkdir(parents=True, exist_ok=True)
llvm = release.build_llvm(out)
release.build_lumen(out, llvm, rust)
print('built', out / 'LumenRecast.exe')
