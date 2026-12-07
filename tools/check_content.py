"""Refuse files that look like game content, keys or generated game code.

Runs in CI on every push and pull request, and locally as the pre-commit hook
(.githooks/pre-commit). With no arguments it checks every tracked file; with
--staged it checks the files staged for the next commit.

Standard library only, so it runs before any environment is set up.
"""

import argparse
import re
import struct
import subprocess
import sys
from pathlib import Path

MAX_BYTES = 1024 * 1024

# Our own files that are larger than the limit: the Russian text, the font skeletons (our Cyrillic glyphs, game glyphs
# blank) and the launcher background.
LARGE_OK = re.compile(r"(^|/)(ru-patcher/data/ru/dat_ru\.json|ru-patcher/data/fonts-skel/[^/]+\.bffnt|"
                      r"launcher-lumen/assets/launcher-bg\.png)$")

# Switch containers, executables and game data formats.
BLOCKED_SUFFIXES = {
    ".xci", ".xcz", ".nsp", ".nsz", ".nca", ".ncz", ".tik", ".cert",
    ".nso", ".nro", ".nrr", ".npdm", ".keys",
    ".bfres", ".bntx", ".bnsh", ".sarc", ".szs", ".zs", ".pack", ".byml",
    ".bgyml", ".msbt", ".bars", ".bwav", ".bfwav", ".bfstm", ".bfttf",
    ".bfotf", ".sharcb", ".webm",
}

# ExeFS modules carry no extension.
BLOCKED_NAMES = {"main", "sdk", "rtld", "subsdk0", "subsdk1", "main.npdm"}

# Written by the code generator into every file it emits.
GENERATED_MARKER = "TOTK_RECOMP_" + "GENERATED_FROM_GAME_CODE"

# A prod.keys / title.keys line: name containing key, kek or seed, then hex.
KEY_LINE = re.compile(
    r"^\s*[A-Za-z0-9_]*(key|kek|seed)[A-Za-z0-9_]*\s*=\s*[0-9A-Fa-f]{32,}\s*$",
    re.MULTILINE,
)


def list_files(staged: bool) -> list[Path]:
    if staged:
        cmd = ["git", "diff", "--cached", "--name-only", "--diff-filter=ACMR", "-z"]
    else:
        # Tracked files plus untracked ones that are not ignored: everything a commit could pick up.
        cmd = ["git", "ls-files", "-z", "--cached", "--others", "--exclude-standard"]
    out = subprocess.run(cmd, check=True, capture_output=True).stdout
    return [Path(p) for p in out.decode("utf-8").split("\0") if p]


SHADER_LIST_NAME = "za-shader-list.bin"
SHADER_LIST_REC = 4 + 32 + 32 + 147 + 1   # shader-prep/prepare_shaders.py ANS_REC
SHADER_LIST_MAX = 2 * 1024 * 1024


def shader_list_problems(path: Path) -> list[str]:
    """The one game-derived-looking binary that is allowed in the repository: the list of shader code hashes with their
    bind state. Only that shape passes: magic, version, record size, whole records, a known stage in each, and a size
    far too small to hold any shader code."""
    b = path.read_bytes()
    if len(b) > SHADER_LIST_MAX:
        return ["shader list over %d KiB" % (SHADER_LIST_MAX // 1024)]
    if b[:8] != b"TOTKSANS" or struct.unpack_from("<II", b, 8) != (1, SHADER_LIST_REC):
        return ["not a shader list (header)"]
    body = b[16:]
    if len(body) % SHADER_LIST_REC:
        return ["shader list body is not a whole number of records"]
    for i in range(0, len(body), SHADER_LIST_REC):
        if struct.unpack_from("<I", body, i)[0] not in (0, 4, 5):
            return ["shader list record %d has an unknown stage" % (i // SHADER_LIST_REC)]
    return []


PIPELINE_KEYS_NAME = "pipeline-keys-starter.bin"
PIPELINE_KEYS_REC = 424   # sizeof(KeyRec), runtime/vk_pipeline.c
PIPELINE_KEYS_HEAD = 80   # sizeof(KeysHeader): magic, version, record size, main build id


def pipeline_keys_problems(path: Path) -> list[str]:
    """The starter pipeline key set: pipeline states and shader ids. Only that shape passes: the header the runtime
    reads, a build id in hex, whole records, and a size under the general limit."""
    b = path.read_bytes()
    if len(b) > MAX_BYTES:
        return ["pipeline key set over %d KiB" % (MAX_BYTES // 1024)]
    if len(b) < PIPELINE_KEYS_HEAD or b[:8] != b"TOTKPKEY" or struct.unpack_from("<II", b, 8) != (4, PIPELINE_KEYS_REC):
        return ["not a pipeline key set (header)"]
    if not re.fullmatch(rb"[0-9A-Fa-f]{64}", b[16:PIPELINE_KEYS_HEAD]):
        return ["pipeline key set without a build id"]
    if (len(b) - PIPELINE_KEYS_HEAD) % PIPELINE_KEYS_REC:
        return ["pipeline key set body is not a whole number of records"]
    return []


def problems_for(path: Path, allow_large: bool = False) -> list[str]:
    """allow_large: files over MAX_BYTES (toolchain binaries in a release folder) are checked for the generated marker
    only, not refused."""
    found = []
    if path.name == SHADER_LIST_NAME and path.is_file():
        return shader_list_problems(path)
    if path.name == PIPELINE_KEYS_NAME and path.is_file():
        return pipeline_keys_problems(path)
    if path.suffix.lower() in BLOCKED_SUFFIXES:
        found.append(f"blocked file type {path.suffix}")
    if path.name.lower() in BLOCKED_NAMES:
        found.append("name of a Switch executable module")
    if not path.is_file():
        return found
    size = path.stat().st_size
    if size > MAX_BYTES and (allow_large or LARGE_OK.search(path.as_posix())):
        if GENERATED_MARKER.encode() in path.read_bytes():
            found.append("generated from game code")
        return found
    if size > MAX_BYTES:
        found.append(f"{size // 1024} KiB, over the {MAX_BYTES // 1024} KiB limit")
        return found
    data = path.read_bytes()
    if GENERATED_MARKER.encode() in data:
        found.append("generated from game code")
    if KEY_LINE.search(data.decode("utf-8", errors="ignore")):
        found.append("contains a key in prod.keys format")
    return found


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--staged", action="store_true", help="check staged files only")
    args = parser.parse_args()

    failed = False
    for path in list_files(args.staged):
        for problem in problems_for(path):
            print(f"{path}: {problem}")
            failed = True
    if failed:
        print("\nGame content, keys and generated game code never go into the repository.")
        print("See CONTRIBUTING.md.")
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
