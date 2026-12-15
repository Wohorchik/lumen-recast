"""Build LumenRecast.exe with the same code the release uses (make_release.build_llvm / build_lumen).

Downloads only the pinned, hash-checked llvm-mingw compiler; needs no game files. Windows only.
Usage: python tools/ci/build_launcher.py [out-dir]   (default build/ci-launcher)
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import make_release as release  # noqa: E402

out = Path(sys.argv[1] if len(sys.argv) > 1 else 'build/ci-launcher').resolve()
out.mkdir(parents=True, exist_ok=True)
llvm = release.build_llvm(out)
release.build_lumen(out, llvm)
print('built', out / 'LumenRecast.exe')
