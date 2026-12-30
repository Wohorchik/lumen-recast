"""Unpacks the Mega Dimension DLC of Pokemon Legends: Z-A from the player's own dump into the game folder.

  python tools/za_dlc.py --dlc DLC.nsp --keys prod.keys --out GAME_FOLDER [--work DIR]

The DLC (data id 0100F43008C45002, add-on index 2 of base id 0100F43008C45000) is a licence: its Data NCA holds a
small RomFS with one empty keyfile.dat, and everything it unlocks is already in the 2.0.2 update. This reads that
RomFS out of the player's NSP/NSZ (or a combined package that holds it), checks the NCA header hash and all six IVFC
levels, and writes its files to GAME_FOLDER/aoc/0100f43008c45002/, where runtime/aoc.c looks. Nothing is generated:
without the player's file there is no DLC.

Errors (DlcError.kind), each with a fixed line for the launcher (Russian and English) (DlcError.player):
  missing   a file is not there
  not_dlc   the file holds no Mega Dimension data (another DLC, the game itself, or a damaged file)
  no_ticket the DLC NCA is rights-managed and the file carries no common ticket for it
  keys      prod.keys lacks a key this file needs
  bad       a header or IVFC hash failed, or the RomFS is not readable
Keys and title keys stay in memory and are never printed; error texts name key slots, never their values.
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VENDOR = ROOT / 'tools' / 'vendor' / 'macnativegames'
for p in (ROOT / 'tools', VENDOR):
    if str(p) not in sys.path:
        sys.path.insert(0, str(p))

ZA_DLC_ID = '0100F43008C45002'
ZA_DLC_FOLDER = ZA_DLC_ID.lower()
KEYFILE = 'keyfile.dat'
DATA_TYPES = (4, 5)          # NCA content type: Data, PublicData
MAX_ROMFS = 64 * 2**20       # the official RomFS is 604 bytes; anything this large is not the licence package

def tr(ru, en):
    """The player's text in the launcher's language: it passes LUMEN_UI_LANG (launcher.cpp, prepare_start)."""
    return en if os.environ.get('LUMEN_UI_LANG') == 'en' else ru


PLAYER = {
    'missing': ('Файл DLC не найден. Укажите файл DLC Mega Dimension (.nsp или .nsz) ещё раз.',
                'The DLC file was not found. Pick the Mega Dimension DLC file (.nsp or .nsz) again.'),
    'not_dlc': ('Это не DLC Mega Dimension или файл повреждён. Нужен дамп DLC для Pokémon Legends: Z-A '
                '(0100F43008C45002).',
                'This is not the Mega Dimension DLC, or the file is damaged. A dump of the DLC for Pokémon Legends: Z-A '
                '(0100F43008C45002) is needed.'),
    'no_ticket': ('В файле DLC нет тикета. Снимите DLC с консоли вместе с тикетом (common ticket) и укажите его ещё раз.',
                  'The DLC file has no ticket. Dump the DLC from your console with its ticket (common ticket) and pick it '
                  'again.'),
    'keys': ('В prod.keys не хватает ключа для этого DLC. Снимите ключи с консоли с прошивкой не старше игры.',
             'prod.keys lacks the key for this DLC. Dump the keys from a console whose firmware is no older than the game.'),
    'bad': ('Файл DLC повреждён: проверка не прошла. Снимите DLC с консоли ещё раз.',
            'The DLC file is damaged: verification failed. Dump the DLC from your console again.'),
}


class DlcError(Exception):
    def __init__(self, kind, why):
        super().__init__(why)
        self.kind = kind
        self.player = tr(*PLAYER[kind])


def target_folder(out):
    return Path(out) / 'aoc' / ZA_DLC_FOLDER


def installed(out):
    """The DLC folder of a previous run, complete (keyfile.dat present)."""
    return (target_folder(out) / KEYFILE).is_file()


def _vendor():
    import extract_exefs   # tools/vendor/macnativegames
    return extract_exefs


def _classify(e):
    """A vendor ValueError as a DlcError; its text names slots and checks, never key values."""
    msg = str(e)
    if 'Missing common ticket' in msg or 'Personalized' in msg:
        return DlcError('no_ticket', msg)
    if 'Missing ' in msg and 'prod.keys' in msg:
        return DlcError('keys', msg)
    if 'NCA3' in msg or 'header_key' in msg:
        return DlcError('keys', msg)
    if 'Expected an XCI or NSP' in msg:
        return DlcError('not_dlc', msg)
    return DlcError('bad', msg)


def _dlc_records(f, entries, keys):
    v = _vendor()
    records = v.nca_inventory(f, entries, keys)
    data = [(r, h) for r, h in records if r['title_id'] == ZA_DLC_ID and r['content_type'] in DATA_TYPES]
    if not data:
        found = sorted({r['title_id'] for r, _ in records})
        raise DlcError('not_dlc', f'no Data NCA of {ZA_DLC_ID} (titles in the file: {", ".join(found) or "none"})')
    if len(data) > 1:
        raise DlcError('bad', f'{len(data)} Data NCAs of {ZA_DLC_ID} in one file')
    return data[0]


def _read_romfs(f, record, hdr, ctr_key):
    """The RomFS image of the NCA's IVFC section, every block checked against the FS header's master hash."""
    from cryptography.hazmat.primitives.ciphers import modes
    v = _vendor()
    base = v.record_offset(record)
    for i in range(4):
        start, end = struct.unpack_from('<II', hdr, 0x240 + i * 16)
        if not start:
            continue
        fs = hdr[0x400 + 512 * i:0x600 + 512 * i]
        v.require(hashlib.sha256(fs).digest() == hdr[0x280 + 32 * i:0x2a0 + 32 * i], 'FS header hash')
        if fs[2:5] != bytes([0, 3, 3]):   # RomFS, IVFC hash, AES-CTR
            continue
        v.require(fs[8:12] == b'IVFC' and struct.unpack_from('<III', fs, 12) == (0x20000, 32, 7),
                  'Unsupported IVFC layout')
        levels = [struct.unpack_from('<QQII', fs, 0x18 + j * 24) for j in range(6)]
        v.require(levels[-1][1] <= MAX_ROMFS, 'RomFS too large for the DLC licence')

        def read(relative, size):
            v.require(0 <= relative <= relative + size <= (end - start) * 512, 'Section bounds')
            absolute = start * 512 + relative
            aligned = absolute & ~15
            skip = absolute - aligned
            iv = fs[0x140:0x148][::-1] + (aligned // 16).to_bytes(8, 'big')
            return v.decrypt(ctr_key, modes.CTR(iv), v.read_at(f, base + aligned, size + skip))[skip:]

        parent = fs[0xc8:0xe8]
        for level, (offset, size, power, reserved) in enumerate(levels):
            v.require(12 <= power <= 24 and reserved == 0, 'IVFC block size')
            block = 1 << power
            v.require(len(parent) >= (size + block - 1) // block * 32, 'IVFC parent size')
            chunk = read(offset, size)
            for index, j in enumerate(range(0, len(chunk), block)):
                payload = chunk[j:j + block]
                v.require(hashlib.sha256(payload + bytes(block - len(payload))).digest() ==
                          parent[index * 32:index * 32 + 32], f'IVFC level {level} block {index} failed')
            parent = chunk
        return parent   # level 5: the RomFS image
    raise DlcError('not_dlc', f'the Data NCA of {ZA_DLC_ID} has no RomFS section')


def romfs_files(image):
    """[(path, bytes)] of a RomFS image (vendor index_romfs: bounds, cycles and unsafe names refused)."""
    import tempfile
    from extract_romfs import index_romfs
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / 'romfs.bin'
        path.write_bytes(image)
        listed = index_romfs(path)
    return [(e['path'], image[e['offset']:e['offset'] + e['size']]) for e in listed]


def extract(dlc, keys_path, out, work=None, log=print):
    """Writes out/aoc/0100f43008c45002/ from the player's DLC file; returns a summary dict (no key material)."""
    dlc, keys_path, out = Path(dlc), Path(keys_path), Path(out)
    for p in (dlc, keys_path):
        if not p.is_file():
            raise DlcError('missing', f'{p}: no such file')
    v = _vendor()
    try:
        keys = v.load_keys(keys_path)
    except ValueError as e:
        raise DlcError('keys', str(e)) from None
    source = dlc
    try:
        with dlc.open('rb') as f:
            _, entries = v.container_entries(f, dlc.stat().st_size)
    except ValueError as e:
        raise DlcError('not_dlc', str(e)) from None
    if any(name.lower().endswith('.ncz') for name, _, _ in entries):
        # an NSZ holds compressed NCZ entries: unpack it to an NSP first (tools/ncz.py, Python 3.14)
        import za_recon
        work = Path(work) if work is not None else out / 'prepare-work'
        work.mkdir(parents=True, exist_ok=True)
        source = za_recon.plain_container(dlc, work, 'dlc')
    try:
        with source.open('rb') as f:
            _, entries = v.container_entries(f, source.stat().st_size)
            record, hdr = _dlc_records(f, entries, keys)
            rights_managed = hdr[0x230:0x240] != bytes(16)
            tickets = v.common_tickets(f, entries)
            if rights_managed and hdr[0x230:0x240] not in tickets:
                raise DlcError('no_ticket', 'the DLC NCA is rights-managed and the file has no common ticket for it')
            ctr_key = v.nca_ctr_key(hdr, keys, tickets)
            image = _read_romfs(f, record, hdr, ctr_key)
    except DlcError:
        raise
    except ValueError as e:
        raise _classify(e) from None
    try:
        files = romfs_files(image)
    except ValueError as e:
        raise DlcError('bad', f'RomFS: {e}') from None
    names = {path: len(data) for path, data in files}
    if KEYFILE not in names:
        raise DlcError('not_dlc', f'the RomFS of {ZA_DLC_ID} has no {KEYFILE} (files: {sorted(names)})')
    official = list(names) == [KEYFILE] and names[KEYFILE] == 0
    if not official:
        # Hexveil #383: a 692-byte package with other files made the title screen say "Downloadable content
        # purchased" and the first DLC mission never started. Written anyway: the runtime logs a warning too.
        log(f'dlc: WARNING: the RomFS holds {len(names)} file(s), {KEYFILE} of {names[KEYFILE]} bytes; the known '
            f'official data is one empty {KEYFILE}')

    target = target_folder(out)
    staging = target.with_name(target.name + '.partial')
    if staging.exists():
        shutil.rmtree(staging)
    for path, data in files:
        dest = staging.joinpath(*path.split('/'))
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_bytes(data)
    if target.exists():
        shutil.rmtree(target)
    os.replace(staging, target)
    summary = dict(title=ZA_DLC_ID, nca=record['name'], rights_managed=rights_managed, romfs_size=len(image),
                   files=[dict(path=p, size=n) for p, n in sorted(names.items())], official_layout=official,
                   integrity='NCA FS header and all six IVFC levels verified; RSA signatures not checked')
    (out / 'aoc' / 'dlc-report.json').write_text(json.dumps(summary, indent=2) + '\n', encoding='utf-8')
    log(f'dlc: Mega Dimension unpacked to {target} ({len(names)} file(s), RomFS {len(image)} bytes)')
    return summary


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--dlc', type=Path, required=True, help="the player's Mega Dimension DLC (.nsp or .nsz)")
    ap.add_argument('--keys', type=Path, required=True, help='prod.keys (never printed)')
    ap.add_argument('--out', type=Path, required=True, help='the game folder (aoc/ is written inside it)')
    ap.add_argument('--work', type=Path, help='scratch folder for unpacking an NSZ (default: prepare-work in --out)')
    a = ap.parse_args(argv)
    try:
        extract(a.dlc, a.keys, a.out, a.work)
    except DlcError as e:
        print(f'dlc: {e.kind}: {e}', file=sys.stderr)
        print(e.player, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    sys.exit(main())
