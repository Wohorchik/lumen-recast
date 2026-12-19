"""tools/za_dlc.py on small made-up DLC packages: an NSP with a common ticket and a Data NCA whose AES-CTR RomFS
section has six IVFC levels, built here with made-up keys. No game files, no real keys.

Run: python tests/za_dlc_test.py
"""
import hashlib
import io
import os
import struct
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import za_dlc  # noqa: E402

GEN = 0x15                                    # NCA key generation byte; titlekek_14 decrypts the title key
HEADER_KEY = bytes(range(32))
TITLEKEK = bytes(range(0x40, 0x50))
TITLE_KEY = bytes(range(0x80, 0x90))
CTR_HI = bytes(range(0xa0, 0xa8))
POWER = 14
BLOCK = 1 << POWER


def ecb(key, data, encrypt=True):
    c = Cipher(algorithms.AES(key), modes.ECB())
    op = c.encryptor() if encrypt else c.decryptor()
    return op.update(data) + op.finalize()


def romfs(files):
    """A RomFS image of (name, data) pairs in the root folder."""
    dirs = struct.pack('<6I', 0, 0xffffffff, 0xffffffff, 0 if files else 0xffffffff, 0xffffffff, 0)
    entries, data = b'', b''
    for i, (name, body) in enumerate(files):
        raw = name.encode()
        nxt = 0xffffffff if i == len(files) - 1 else len(entries) + 32 + len(raw) + (-len(raw) % 4)
        entries += struct.pack('<IIQQII', 0, nxt, len(data), len(body), 0xffffffff, len(raw)) + raw + bytes(-len(raw) % 4)
        data += body + bytes(-len(body) % 16)
    dir_hash = file_hash = struct.pack('<I', 0)
    off = 80
    table = []
    for part in (dir_hash, dirs, file_hash, entries):
        table += [off, len(part)]
        off += len(part)
    data_off = (off + 15) & ~15
    head = struct.pack('<10Q', 80, *table, data_off)
    image = head + dir_hash + dirs + file_hash + entries
    return image + bytes(data_off - len(image)) + data


def ivfc(image):
    """(levels as bytes 0..5, master hash): each level holds the SHA-256 of the next level's blocks."""
    levels = [image]
    for _ in range(5):
        below = levels[0]
        hashes = b''.join(hashlib.sha256(below[i:i + BLOCK].ljust(BLOCK, b'\0')).digest()
                          for i in range(0, max(len(below), 1), BLOCK))
        levels.insert(0, hashes)
    master = hashlib.sha256(levels[0].ljust(BLOCK, b'\0')).digest()
    return levels, master


def nca(title_id, image, rights_id, content_type=4, damage=False):
    levels, master = ivfc(image)
    body, table = b'', []
    for level in levels:
        table.append((len(body), len(level)))
        body += level + bytes(-len(level) % BLOCK)
    body += bytes(-len(body) % 512)
    start = 0xc00 // 512
    fs = bytearray(512)
    struct.pack_into('<H', fs, 0, 2)
    fs[2:5] = bytes([0, 3, 3])
    fs[8:12] = b'IVFC'
    struct.pack_into('<III', fs, 12, 0x20000, 32, 7)
    for j, (offset, size) in enumerate(table):
        struct.pack_into('<QQII', fs, 0x18 + j * 24, offset, size, POWER, 0)
    fs[0xc8:0xe8] = master
    fs[0x140:0x148] = CTR_HI[::-1]
    iv = CTR_HI + (start * 512 // 16).to_bytes(8, 'big')
    secret = Cipher(algorithms.AES(TITLE_KEY), modes.CTR(iv)).encryptor().update(body)
    if damage:
        secret = bytearray(secret)
        secret[table[5][0] + 3] ^= 1   # a byte of the RomFS level
        secret = bytes(secret)
    hdr = bytearray(0xc00)
    hdr[0x200:0x204] = b'NCA3'
    hdr[0x205], hdr[0x206], hdr[0x207], hdr[0x220] = content_type, 2, 0, GEN
    struct.pack_into('<Q', hdr, 0x208, 0xc00 + len(secret))
    struct.pack_into('<Q', hdr, 0x210, int(title_id, 16))
    hdr[0x230:0x240] = rights_id
    struct.pack_into('<II', hdr, 0x240, start, start + len(secret) // 512)
    hdr[0x280:0x2a0] = hashlib.sha256(bytes(fs)).digest()
    hdr[0x400:0x600] = fs
    xts = b''.join(Cipher(algorithms.AES(HEADER_KEY), modes.XTS(i.to_bytes(16, 'big'))).encryptor()
                   .update(bytes(hdr[i * 512:(i + 1) * 512])) for i in range(6))
    return xts + secret


def ticket(rights_id):
    t = bytearray(0x140 + 0x180)
    struct.pack_into('<I', t, 0, 0x10004)
    body = 0x140
    t[body + 0x40:body + 0x50] = ecb(TITLEKEK, TITLE_KEY)
    t[body + 0x141] = 0
    t[body + 0x160:body + 0x170] = rights_id
    return bytes(t)


def pfs0(files):
    strings = b''.join(name.encode() + b'\0' for name, _ in files)
    strings += bytes(-(16 + 0x18 * len(files) + len(strings)) % 0x20)
    head = b'PFS0' + struct.pack('<III', len(files), len(strings), 0)
    offset = name_at = 0
    for name, data in files:
        head += struct.pack('<QQII', offset, len(data), name_at, 0)
        offset += len(data)
        name_at += len(name) + 1
    return head + strings + b''.join(data for _, data in files)


class Packages(unittest.TestCase):
    """A made-up prod.keys and DLC packages in a scratch folder."""
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        self.keys = self.dir / 'prod.keys'
        self.keys.write_text(f'header_key = {HEADER_KEY.hex()}\ntitlekek_{GEN - 1:02x} = {TITLEKEK.hex()}\n')
        self.out = self.dir / 'game'
        self.rights = bytes.fromhex(za_dlc.ZA_DLC_ID) + bytes(7) + bytes([GEN])

    def tearDown(self):
        self.tmp.cleanup()

    def package(self, files=(('keyfile.dat', b''),), title=za_dlc.ZA_DLC_ID, with_ticket=True, damage=False,
                content_type=4):
        n = nca(title, romfs(list(files)), self.rights, content_type, damage)
        items = [(hashlib.sha256(n).hexdigest()[:32] + '.nca', n)]
        if with_ticket:
            items.append((self.rights.hex() + '.tik', ticket(self.rights)))
        path = self.dir / 'dlc.nsp'
        path.write_bytes(pfs0(items))
        return path

    def run_extract(self, path):
        log = io.StringIO()
        with redirect_stdout(log):
            summary = za_dlc.extract(path, self.keys, self.out)
        return summary, log.getvalue()

    def assert_fails(self, kind, path):
        with self.assertRaises(za_dlc.DlcError) as e:
            self.run_extract(path)
        self.assertEqual(e.exception.kind, kind, str(e.exception))
        self.assertFalse(za_dlc.installed(self.out))
        for secret in (HEADER_KEY, TITLEKEK, TITLE_KEY):
            self.assertNotIn(secret.hex(), str(e.exception).lower())
        return e.exception


class DlcTest(Packages):
    def test_official_layout(self):
        summary, log = self.run_extract(self.package())
        key = self.out / 'aoc' / '0100f43008c45002' / 'keyfile.dat'
        self.assertTrue(key.is_file())
        self.assertEqual(key.stat().st_size, 0)
        self.assertTrue(summary['official_layout'])
        self.assertTrue(summary['rights_managed'])
        self.assertTrue((self.out / 'aoc' / 'dlc-report.json').is_file())
        self.assertNotIn('WARNING', log)
        for secret in (HEADER_KEY, TITLEKEK, TITLE_KEY):
            self.assertNotIn(secret.hex(), log.lower())
            self.assertNotIn(secret.hex(), (self.out / 'aoc' / 'dlc-report.json').read_text().lower())
        self.assertTrue(za_dlc.installed(self.out))

    def test_public_data_and_rerun(self):
        self.run_extract(self.package(content_type=5))
        self.run_extract(self.package())   # a second run replaces the folder
        self.assertEqual(sorted(p.name for p in (self.out / 'aoc' / '0100f43008c45002').iterdir()), ['keyfile.dat'])

    def test_other_layout_is_written_with_a_warning(self):
        summary, log = self.run_extract(self.package((('keyfile.dat', b'x' * 5), ('other.bin', os.urandom(40)))))
        self.assertFalse(summary['official_layout'])
        self.assertIn('WARNING', log)
        self.assertEqual((self.out / 'aoc' / '0100f43008c45002' / 'other.bin').stat().st_size, 40)

    def test_no_keyfile(self):
        self.assert_fails('not_dlc', self.package((('readme.txt', b'hi'),)))

    def test_other_title(self):
        self.assert_fails('not_dlc', self.package(title='0100F43008C45001'))   # Switch 2 Edition, not the DLC

    def test_not_a_package(self):
        path = self.dir / 'junk.nsp'
        path.write_bytes(os.urandom(4096))
        self.assert_fails('not_dlc', path)

    def test_no_ticket(self):
        e = self.assert_fails('no_ticket', self.package(with_ticket=False))
        self.assertIn('тикет', e.player)

    def test_missing_titlekek(self):
        self.keys.write_text(f'header_key = {HEADER_KEY.hex()}\n')
        self.assert_fails('keys', self.package())

    def test_wrong_header_key(self):
        self.keys.write_text(f'header_key = {bytes(range(1, 33)).hex()}\ntitlekek_{GEN - 1:02x} = {TITLEKEK.hex()}\n')
        self.assert_fails('keys', self.package())

    def test_damaged(self):
        self.assert_fails('bad', self.package(damage=True))

    def test_missing_file(self):
        self.assert_fails('missing', self.dir / 'nothing.nsp')


class PrepareTest(Packages):
    """installer/prepare_za.py --dlc-only: the step the launcher runs to add the DLC to a ready game."""
    def prepare(self, *args):
        sys.path.insert(0, str(ROOT / 'installer'))
        import prepare_za
        root = self.dir / 'release'
        (root / 'tools').mkdir(parents=True, exist_ok=True)
        with redirect_stdout(io.StringIO()):
            code = prepare_za.main(['--root', str(root), '--out', str(self.out), *map(str, args)])
        logs = root / 'logs'
        note = (logs / 'prepare-dlc.txt').read_text(encoding='utf-8') if (logs / 'prepare-dlc.txt').is_file() else ''
        err = (logs / 'prepare-error.txt').read_text(encoding='utf-8') if (logs / 'prepare-error.txt').is_file() else ''
        return code, note, err

    def test_dlc_only(self):
        path = self.package()
        code, _, err = self.prepare('--dlc-only', '--dlc', path, '--keys', self.keys)
        self.assertEqual(code, 1)   # no ready game yet
        self.assertIn('Сначала установите игру', err)
        self.out.mkdir(parents=True, exist_ok=True)
        (self.out / '.lumen-ready').write_text('ready\n')
        code, note, _ = self.prepare('--dlc-only', '--dlc', path, '--keys', self.keys)
        self.assertEqual(code, 0)
        self.assertIn('установлено', note)
        self.assertTrue(za_dlc.installed(self.out))

    def test_dlc_only_failure(self):
        self.out.mkdir(parents=True, exist_ok=True)
        (self.out / '.lumen-ready').write_text('ready\n')
        code, note, err = self.prepare('--dlc-only', '--dlc', self.package(with_ticket=False), '--keys', self.keys)
        self.assertEqual(code, 4)
        self.assertIn('тикет', note)
        self.assertIn('тикет', err)
        self.assertFalse(za_dlc.installed(self.out))

    def test_dlc_needs_keys(self):
        code, _, err = self.prepare('--dlc-only', '--dlc', self.package())
        self.assertEqual(code, 1)
        self.assertIn('prod.keys', err)


if __name__ == '__main__':
    unittest.main()
