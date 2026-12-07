"""Z-A 2.0.2 version gate for --prepare, without SHA-256 hashes of the game files.

The player's game is accepted when the extracted ExeFS matches what 2.0.2 ships:

  * main (an NSO0 module) carries the Build ID 0x40..0x54 of the module header; its first eight bytes must be
    B1F12FD919EAE86A;
  * main.npdm names the base title 0100F43008C44000 (little-endian u64 in the ACI0 block).

The update file name (version 393216 = 2.0.2) is checked by the caller, from the file name the player chose.
Errors name what was found and what was expected, and the file that failed.
"""
import struct
from pathlib import Path

BASE_TITLE = 0x0100F43008C44000
BUILD_ID_PREFIX = bytes.fromhex('B1F12FD919EAE86A')
NSO_MAGIC = b'NSO0'
BUILD_ID_OFFSET = 0x40
BUILD_ID_LEN = 0x20


class VersionMismatch(Exception):
    """Raised when the extracted game is not the 2.0.2 build; the message names the file, expected and found."""


def check_main(main_path):
    data = Path(main_path).read_bytes()[:BUILD_ID_OFFSET + BUILD_ID_LEN]
    if data[:4] != NSO_MAGIC:
        raise VersionMismatch(f'{main_path}: not an NSO module (expected magic NSO0, found {data[:4]!r})')
    found = data[BUILD_ID_OFFSET:BUILD_ID_OFFSET + 8]
    if found != BUILD_ID_PREFIX:
        raise VersionMismatch(f'{main_path}: Build ID {found.hex().upper()} does not match 2.0.2 '
                              f'({BUILD_ID_PREFIX.hex().upper()})')


def check_npdm(npdm_path):
    data = Path(npdm_path).read_bytes()
    if data[:4] != b'META':
        raise VersionMismatch(f'{npdm_path}: not an NPDM (expected magic META)')
    if struct.pack('<Q', BASE_TITLE) not in data:
        raise VersionMismatch(f'{npdm_path}: base title 0100F43008C44000 not found')


def check_exefs(exefs_dir):
    """Raises VersionMismatch unless exefs_dir holds the 2.0.2 main module and main.npdm."""
    exefs = Path(exefs_dir)
    for name in ('main', 'main.npdm'):
        if not (exefs / name).is_file():
            raise VersionMismatch(f'{exefs / name}: missing')
    check_main(exefs / 'main')
    check_npdm(exefs / 'main.npdm')


def write_local_expected(exefs_dir, out_json):
    """After check_exefs passed: the SHA-256 of each module of the player's own ExeFS, in the expected-file format
    build_game.py --expected reads. The file is made on the player's machine from their files and is never shipped,
    so the release carries no game-file hashes. Returns the path written."""
    import hashlib
    import json
    exefs = Path(exefs_dir)
    check_exefs(exefs)
    hashes = {}
    for path in sorted(exefs.iterdir()):
        if path.is_file() and path.name in ('main', 'main.npdm', 'rtld', 'sdk', 'subsdk0', 'subsdk1'):
            hashes[path.name] = hashlib.sha256(path.read_bytes()).hexdigest()
    out = Path(out_json)
    out.write_text(json.dumps({'version': '2.0.2', 'exefs_sha256': hashes}, indent=2) + '\n', encoding='utf-8')
    return out
