"""The C++ mod installer and the Rust one on the same archives: what they print, every file they leave and their exit
code. Builds launcher-lumen/mods/ and launcher-lumen/rust/mods_rs.cpp with parity/mods_batch.cpp, then feeds both the
fixed cases below, `count` random archives and damaged copies of them.

    python rust/parity/mods_parity.py [count] [seed] [--cxx clang++] [--lib rust/target/release/liblumen_launcher.a]

Stops with exit code 1 at the first difference and keeps the case. As Windows programs under Wine:

    --cxx .../x86_64-w64-mingw32-clang++ --flags=-static --lib rust/target/x86_64-pc-windows-gnullvm/release/...
    --link "-lkernel32 -lntdll -luserenv -lws2_32 -ldbghelp -lsynchronization -luser32" --run-with wine
"""
import argparse
import collections
import concurrent.futures
import json
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import zlib
from dataclasses import dataclass, field, replace
from pathlib import Path

RUST = Path(__file__).resolve().parents[1]
LAUNCHER = RUST.parent / 'launcher-lumen'
OURS = '0100F43008C44000'
OTHER = '0100F2C0115B6000'
FULL = 0xFFFFFFFF


# ---- archives

@dataclass
class Entry:
    name: bytes
    data: bytes = b''
    method: int = 0
    flags: int = 0
    made_by: int = 0
    attributes: int = 0
    crc: int | None = None
    unpacked: int | None = None   # the size the directory says, when it lies
    packed: bytes | None = None   # the stream, when it is not data's own
    big: bool = False             # sizes and offset in a Zip64 field
    extra: bytes = b''
    comment: bytes = b''
    local_extra: bytes = b''
    offset: int | None = None


def deflate(data, level=6):
    c = zlib.compressobj(level, zlib.DEFLATED, -15)
    return c.compress(data) + c.flush()


def build(entries, zip64_end=False, comment=b'', prefix=b''):
    out, cd = bytearray(prefix), bytearray()
    for e in entries:
        at = len(out) if e.offset is None else e.offset
        packed = e.packed if e.packed is not None else deflate(e.data) if e.method == 8 else e.data
        unpacked = len(e.data) if e.unpacked is None else e.unpacked
        crc = zlib.crc32(e.data) if e.crc is None else e.crc
        wide = e.big or unpacked > FULL
        size = (FULL, FULL) if wide else (len(packed), unpacked)
        common = struct.pack('<HHHHHIII', 20, e.flags, e.method, 0, 0x21, crc, *size)
        out += b'PK\3\4' + common + struct.pack('<HH', len(e.name), len(e.local_extra))
        out += e.name + e.local_extra + packed
        extra = e.extra + (struct.pack('<HHQQQ', 1, 24, unpacked, len(packed), at) if wide else b'')
        cd += b'PK\1\2' + bytes([20, e.made_by]) + common + struct.pack(
            '<HHHHHII', len(e.name), len(extra), len(e.comment), 0, 0, e.attributes, FULL if wide else at)
        cd += e.name + extra + e.comment
    at, n = len(out), len(entries)
    out += cd
    if zip64_end:
        end = len(out)
        out += b'PK\6\6' + struct.pack('<QHHIIQQQQ', 44, 45, 45, 0, 0, n, n, len(cd), at)
        out += b'PK\6\7' + struct.pack('<IQI', 0, end, 1)
    counts = (0xFFFF, 0xFFFF, FULL, FULL) if zip64_end else (n & 0xFFFF, n & 0xFFFF, len(cd), at)
    out += b'PK\5\6' + struct.pack('<HHHHIIH', 0, 0, *counts, len(comment)) + comment
    return bytes(out)


def sparse_block(rnd):
    """A dynamic Deflate block whose codes leave some bit patterns unused, which zlib refuses, and its text."""
    literals = rnd.sample(range(256), rnd.randint(1, 20)) + [256, 257 + rnd.randrange(8)]
    distances = rnd.sample(range(4), rnd.randint(1, 4))

    def lengths(symbols, size):
        out, room = [0] * size, 1 << 15
        for i, s in enumerate(symbols):
            later = len(symbols) - i - 1
            n = next(n for n in range(rnd.randint(1, 15), 16) if (room - (1 << 15 - n)) >= later)
            out[s], room = n, room - (1 << 15 - n)
        return out

    def codes(lens):
        out, code = {}, 0
        for n in range(1, 16):
            for s, length in enumerate(lens):
                if length == n:
                    out[s] = format(code, f'0{n}b')
                    code += 1
            code <<= 1
        return out

    try:
        lit, dist = lengths(literals, 286), lengths(distances, 4)
    except StopIteration:
        return sparse_block(rnd)
    lc, dc = codes(lit), codes(dist)

    def number(v, n):
        return format(v, f'0{n}b')[::-1]

    # the code lengths themselves: symbols 0..15 with four bits each
    order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]
    bits = '1' + number(2, 2) + number(286 - 257, 5) + number(3, 5) + number(15, 4)
    bits += ''.join(number(4 if s < 16 else 0, 3) for s in order)
    bits += ''.join(format(n, '04b') for n in lit + dist)
    text = bytearray()
    for _ in range(rnd.randint(1, 200)):
        if len(text) > 4 and rnd.random() < 0.3:
            length, d = literals[-1], rnd.choice(distances)
            bits += lc[length] + dc[d]
            for _ in range(length - 254):
                text.append(text[-d - 1])
        else:
            s = rnd.choice(literals[:-2])
            bits += lc[s]
            text.append(s)
    bits += lc[256]
    if rnd.random() < 0.2:   # a pattern that may have no code
        bits = bits[:-rnd.randint(1, 20)] + number(rnd.getrandbits(30), 30)
    bits += '0' * (-len(bits) % 8)
    return bytes(int(bits[i:i + 8][::-1], 2) for i in range(0, len(bits), 8)), bytes(text)


# ---- cases

@dataclass
class Case:
    kind: str
    archive: bytes | None                 # None: there is no such file
    actions: str = 'install'
    file: str = 'Pack.zip'
    disk: dict = field(default_factory=dict)   # path -> bytes, None (a folder), or ('link', target)
    other: bytes = b''
    read_only: bool = False


def text(*names, method=0):
    return [Entry(n.encode() if isinstance(n, str) else n, b'data of %d' % i, method) for i, n in enumerate(names)]


GOOD = {
    'root': ['romfs/a/b.bin', 'readme.txt'],
    'root exefs': ['exefs/main.npdm', 'exefs/x.ips', 'romfslite/a'],
    'wrapper': ['Cool Mod v2/', 'Cool Mod v2/romfs/x', 'Cool Mod v2/exefs/a.pchtxt', 'outside.txt'],
    'atmosphere': [f'atmosphere/contents/{OURS}/romfs/y'],
    'generic wrapper': [f'SD/atmosphere/contents/{OURS.lower()}/romfs/y'],
    'contents': [f'contents/{OURS}/exefs/y', 'contents/readme'],
    'title id': [f'My/{OURS}/romfs/y'],
    'exefs_patches': ['Atmosphere/exefs_patches/fix/AB.ips'],
    'several': ['Red/romfs/a', 'Blue/romfs/a', '__MACOSX/Red/romfs/._a', 'Blue/exefs/x'],
    'one name twice': ['a/M/romfs/a', 'b/m/romfs/a', 'c/M/romfs/a', 'd/Mod/romfs/a', 'e/release/romfs/b'],
    'nested roots': ['a/romfs/b/exefs/c', 'a/x', 'a/romfs/c/romfs/d', 'b/exefs/romfs/z'],
    'roots in depth': ['1/2/3/4/romfs/a', '1/2/3/5/6/romfs/a'],
    'too deep': ['1/2/3/4/5/romfs/a'],
    'dots and doubles': ['./romfs//a', 'romfs/./b/', './/./romfs/c/./d'],
    'backslashes': ['M\\romfs\\a', 'M\\romfs\\b\\', 'M/romfs/b/c'],
    'other game': [f'atmosphere/contents/{OTHER}/romfs/y'],
    'both games': [f'atmosphere/contents/{OTHER}/romfs/y', f'atmosphere/contents/{OURS}/romfs/y'],
    'other game twice': [f'{OTHER}/romfs/y', f'x/contents/{OTHER}/a'],
    'file in contents': ['atmosphere/contents/a'],
    'no mod': ['textures/a.png'],
    'folders alone': ['romfs/', 'romfs/a/'],
    'programs': ['M/romfs/a', 'M/install.bat', 'M/romfs/evil.DLL', 'run.exe', 'M/romfs/x.Py', 'M/romfs/exe', '.exe'],
    'programs alone': ['romfs/a.exe'],
    'junk': ['romfs/a', 'romfs/.DS_Store', 'romfs/b/Thumbs.db', 'Desktop.ini', '__MACOSX/romfs/a', 'romfs/._b/c'],
    'cyrillic': ['Мод/romfs/файл', 'мод/romfs/Файл2'],
    'other scripts': ['日本/romfs/テスト', 'é/romfs/Ünï', '😀/romfs/😀'],
    'device-like': ['romfs/com10', 'romfs/console', 'romfs/nul_', 'romfs/lpt', 'romfs/auxiliary.txt'],
    'case folders': ['Romfs/D/a', 'romfs/d/b', 'ROMFS/d/', 'romfs/D/E/f'],
    'odd wrapper': ['a;b#c/romfs/a', '  x/romfs/b', '..y/romfs/c', 'con_/romfs/d', 'z' * 120 + '/romfs/e',
                    'я' * 90 + '/romfs/f'],
    'empty archive': [],
    '64 mods': [f'm{i}/romfs/a' for i in range(64)],
    '65 mods': [f'm{i}/romfs/a' for i in range(65)],
    'every program': ['romfs/ok', *('romfs/a.' + e for e in (
        'exe dll com scr bat cmd ps1 psm1 vbs vbe js jse wsf wsh hta msi msp msix cpl sys lnk url pif reg jar sh py '
        'pyw scf inf chm appx gadget EXE txt ex exes dl_ json c so bin exe.txt txt.exe').split())],
    '32 parts': ['romfs/' + '/'.join('d' * 31)],
}
HOSTILE = [
    'romfs/../../escape', '../romfs/a', '/romfs/a', 'C:/romfs/a', 'romfs\\..\\..\\a', '\\\\host\\share\\a',
    '\\romfs\\a',
    'romfs/a:stream', 'romfs/NUL', 'romfs/com1.txt', 'romfs/LPT0', 'romfs/Aux .x', 'con/a', 'romfs/a. /b',
    'romfs/trail.',
    'romfs/trail ', 'romfs/a*', 'romfs/a?', 'romfs/"', 'romfs/<', 'romfs/>', 'romfs/|', 'romfs/\n', 'romfs/a\0b', '',
    '..',
    'romfs/..', 'romfs/' + 'x' * 201, 'romfs/' + '/'.join('d' * 32), 'romfs/' + 'y/' * 520, 'romfs/...', 'romfs/ ',
    'romfs/\x1f', '//romfs/a',
]
CLASHES = [
    ['romfs/A', 'romfs/a'], ['romfs/a', 'romfs/a/b'], ['romfs/a/b', 'romfs/a'], ['romfs/a/', 'romfs/a'],
    ['romfs/a', 'romfs/a/'], ['romfs/Ф', 'romfs/ф'], ['romfs/ф/x', 'romfs/Ф'], ['M/romfs/a', 'm/romfs/A'],
    ['romfs/a', 'romfs//a'], ['romfs/a', './romfs/a'], ['romfs/a', 'romfs\\a'], ['romfs/é', 'romfs/É'],
    ['romfs/A.exe', 'romfs/a.exe'], ['romfs/x.exe', 'romfs/x.exe/a'], ['a/romfs/x', 'A/ROMFS/X'],
]
CODE_PAGES = [   # names that are not UTF-8, and some that look like it and are not
    'romfs/файл'.encode('cp866'), 'Мод/romfs/a'.encode('cp866'), 'Мод/romfs/a'.encode('cp1251'),
    b'romfs/\xff\xfe', b'romfs/a\x80', b'\xe5\x5c/romfs/a', 'テスト/romfs/ソ'.encode('cp932'), b'romfs/\xc0\xaf\xff',
]
NOT_UNICODE = [b'romfs/\xc0\xaf', b'romfs/\xc0\xae\xc0\xae/a', b'romfs/\xed\xa0\x80', b'romfs/\xf4\x90\x80\x80',
               b'romfs/\xf7\xbf\xbf\xbf', b'\xe0\x80\xaf/romfs/a']
DISKS = [
    {'mods/Pack/romfs/a': b'old', 'mods/Pack/romfs/gone': b'1', 'mods/Else/romfs/x': b'2'},
    {'mods/pack/romfs/a': b'old', 'mods/cool mod V2/readme': b'1', 'mods/МОД/x': b'1'},
    {'mods/Pack': b'a file in its place', 'mods/M/romfs/a': b'old', 'mods/M (2)/x': b'1', 'mods/Red/x': b'1'},
    {'mods': None},
    {'mods': b'a file'},
    {'mods-staging': b'a file'},
    {'mods-staging/old': b'a file', 'mods/Pack/x': b'1'},
    {'mods-staging/0/romfs/a': b'half', 'mods-staging/old': None, 'mods/M/x': b'1'},
    {'mods-staging/0/romfs/a': b'new', 'mods-staging/old/Pack/romfs/a': b'original'},
    {'mods-staging/0/romfs/a': b'new', 'mods-staging/old/Pack/romfs/a': b'older', 'mods/Pack/romfs/a': b'newer'},
    {'mods-staging/old/M/a': b'original', 'mods-staging/old/Red/a': b'original', 'mods/Red/b': b'published'},
    {'mods-staging/old/Pack': b'a file', 'mods-staging/old/Lost/deep/er/x': b'1', 'mods/Else': None},
    {'mods-staging': None},
    {'mods-staging/other/x': b'1', 'mods/Pack/romfs': None},
]
LINKS = [
    {'mods/Pack': ('link', '../precious'), 'precious/keep': b'k', 'mods/M': ('link', 'nowhere')},
    {'mods/Pack/in': ('link', '../../precious'), 'precious/keep': b'k', 'mods/Pack/file': ('link',
     '../../precious/keep')},
    {'mods-staging': ('link', 'precious'), 'precious/old/Pack/keep': b'k'},
    {'mods-staging/old': ('link', '../precious'), 'precious/Pack/keep': b'k'},
    {'mods-staging/old/Pack': ('link', '../../precious'), 'precious/keep': b'k'},
    {'mods-staging/0': ('link', '../precious'), 'precious/keep': b'k', 'mods-staging/x/y': ('link',
     '../../precious/keep')},
    {'mods': ('link', 'elsewhere'), 'elsewhere/Pack/a': b'1'},
    {'mods': ('link', 'nowhere')},
]
FILES = ['Pack.ZIP', 'Мой мод.zip', 'a;b#c.zip', 'Lots.of.dots.zip', '..zip', 'x' * 100 + '.zip', 'mod .zip',
         'romfs.zip',
         'x.rar', 'x.7z', 'noext', '.zip', 'я' * 60 + '.zip', 'Mod.zip']
ACTIONS = ['install', 'install', 'replace', 'replace', 'cancel', 'some', 'probe', 'install,install', 'install,replace',
           'replace,recover', 'recover,install', 'recover', 'cancel,replace', 'other', 'appears']


def damaged(rnd, b):
    """b with a few bytes changed, cut or put in; more often in the directory, where the structure is."""
    b = bytearray(b)
    for _ in range(rnd.choice([1, 1, 1, 2, 3, 8])):
        if not b:
            break
        directory = max(b.find(b'PK\1\2'), 0)
        at = rnd.randrange(directory if rnd.random() < 0.7 else 0, len(b))
        kind = rnd.randrange(8)
        if kind <= 2:
            b[at] = rnd.randrange(256)
        elif kind == 3:
            b[at] ^= 1 << rnd.randrange(8)
        elif kind == 4:
            b[at:at + 4] = rnd.choice([b'\xff' * 4, bytes(4), b'\xfe\xff\xff\xff', b'\0\0\0\x80', b'PK\1\2', b'PK\5\6'])
        elif kind == 5:
            del b[at:at + rnd.choice([1, 2, 10, 50])]
        elif kind == 6:
            b[at:at] = rnd.randbytes(rnd.choice([1, 4, 30]))
        else:
            del b[at:]
    return bytes(b)


class Maker:
    def __init__(self, seed, links, windows):
        self.seed, self.links, self.windows = seed, links, windows

    def fixed(self):
        rnd = random.Random(f'{self.seed} fixed')
        for kind, names in GOOD.items():
            yield Case(kind, build(text(*names)), 'install,replace')
            yield Case(kind, build(text(*names, method=8), zip64_end=True, comment=b'hello'))
            yield Case(kind, build([replace(e, big=True) for e in text(*names)]), 'install,install')
        for name in HOSTILE:
            yield Case('hostile name', build(text('romfs/ok', name)))
            yield Case('hostile name', build(text(name, 'romfs/ok')))
            yield Case('hostile name', build(text('romfs/ok', name + '/')))
        for pair in CLASHES:
            yield Case('clash', build(text(*pair)))
            yield Case('clash', build(text('M/romfs/ok', *('M/' + n for n in pair))))
        for name in CODE_PAGES:
            yield Case('code page', build(text(name, 'romfs/ok')), 'install,replace')
        for name in NOT_UNICODE:
            yield Case('not Unicode', build(text('romfs/ok', name)))
        for made_by in (0, 3, 19):
            for attributes in (0o120777 << 16, 0o100644 << 16, 0o040755 << 16 | 0x10):
                e = Entry(b'romfs/link', b'/etc/passwd', made_by=made_by, attributes=attributes)
                yield Case('link', build([*text('romfs/ok'), e]))
        ok = text('romfs/ok')
        big = rnd.randbytes(70000) + b'abc' * 50000
        for kind, e in [
            ('encrypted', Entry(b'romfs/a', b'x', flags=1)), ('encrypted elsewhere', Entry(b'a', b'x', flags=1)),
            ('method', Entry(b'romfs/a', b'x', method=9)), ('method', Entry(b'romfs/a', b'x', method=12)),
            ('method of a folder', Entry(b'romfs/d/', b'', method=99, flags=1)),
            ('bad CRC', Entry(b'romfs/a', b'hello', crc=1)), ('bad CRC', Entry(b'romfs/a', b'hello', 8, crc=1)),
            ('size', Entry(b'romfs/a', b'hello', unpacked=4)), ('size', Entry(b'romfs/a', b'hello', unpacked=6)),
            ('size', Entry(b'romfs/a', b'hello', 8, unpacked=4)), ('size', Entry(b'romfs/a', b'hello', 8, unpacked=6)),
            ('size', Entry(b'romfs/a', big, 8, unpacked=len(big) - 100)),
            ('size', Entry(b'romfs/a', b'abc' * 13000, 8, unpacked=32768)),
            ('size', Entry(b'romfs/a', b'hello', 8, unpacked=(16 << 30) + 1)),
            ('size', Entry(b'romfs/a', b'hello', 8, unpacked=1 << 30)),
            ('size', Entry(b'romfs/a', b'hello', 8, unpacked=(1 << 64) - 1)),
            ('empty', Entry(b'romfs/a')), ('empty', Entry(b'romfs/a', method=8)),
            ('empty', Entry(b'romfs/a', packed=b'', method=8)),
            ('large', Entry(b'romfs/a', big)), ('large', Entry(b'romfs/a', big, 8)),
            ('large', Entry(b'romfs/a', big, 8, big=True)),
            ('tail after the stream', Entry(b'romfs/a', b'hello', 8, packed=deflate(b'hello') + b'rest')),
            ('offset', Entry(b'romfs/a', b'hello', offset=1 << 31)), ('offset', Entry(b'romfs/a', b'hello', offset=0)),
            ('offset', Entry(b'romfs/a', b'hello', offset=1)),
            ('data in a folder', Entry(b'romfs/d/', b'hello')),
            ('extras', Entry(b'romfs/a', b'hello', extra=b'\xfe\xca\3\0abc', comment=b'note', local_extra=b'12345678')),
            ('extras', Entry(b'romfs/a', b'hello', big=True, extra=b'\xfe\xca\xff\0abc')),
            ('extras', Entry(b'romfs/a', b'hello', big=True, extra=b'\1\0\x08\0\5\0\0\0\0\0\0\0')),
            ('stored block', Entry(b'romfs/a', big[:60000], 8, packed=deflate(big[:60000], 0))),
        ]:
            yield Case(kind, build([*ok, e]), 'install,install')
            yield Case(kind, build([e, *ok]), 'replace')
        five = [Entry(b'romfs/%d' % i, b'1', unpacked=FULL - 1) for i in range(5)]
        yield Case('over 16 GiB', build(five))
        yield Case('just under 16 GiB', build(five[:4]))   # more than some disks have
        yield Case('comment', build(ok, comment=b'PK\5\6' + bytes(18) + b'x' * 100))
        yield Case('comment', build(ok, comment=b'z' * 65535))
        yield Case('comment', build(ok) + b'\0')
        yield Case('prefix', build(ok, prefix=b'MZ' + bytes(100)))
        yield Case('prefix', bytes(10) + build(ok))
        yield Case('prefix', bytes(10) + build(ok, zip64_end=True))
        for junk in (b'', b'not a zip at all, just text', b'PK\5\6', b'PK\5\6' + bytes(18), bytes(100), b'Rar!'):
            yield Case('not a zip', junk)
        yield Case('no file', None)
        for name in FILES + ([] if self.windows else ['con.zip', 'nul .zip']):
            yield Case('file name', build(ok), 'install,replace', file=name)
            yield Case('file name', build(text('SD/romfs/a', 'Mod/romfs/a')), file=name)
        for disk in DISKS + (LINKS if self.links else []):
            for actions in ('recover', 'install', 'replace', 'replace,replace', 'cancel', 'probe', 'some'):
                for names in (['romfs/a'], ['Cool Mod v2/romfs/x', 'M/romfs/a', 'Red/exefs/b', 'мод/romfs/a']):
                    yield Case('disk', build(text(*names)), actions, disk=disk)
            yield Case('disk, damaged archive', build([*ok, Entry(b'romfs/z', b'z', crc=1)]), 'replace', disk=disk)
            yield Case('disk, read-only', build(ok), 'replace', disk=disk, read_only=True)
        for names in (['romfs/a'], ['M/romfs/a', 'N/romfs/a']):
            for disk in ({}, DISKS[0], DISKS[2]):
                yield Case('appeared since', build(text(*names)), 'appears,replace', disk=disk)
        for a, b in (('romfs/a', 'romfs/b'), ('M/romfs/a', 'N/romfs/a'), ('M/romfs/a', 'm/romfs/a'), ('romfs/a', 'x')):
            yield Case('archive changed', build(text(a)), 'other', other=build(text(b)))
            yield Case('archive changed', build(text(a)), 'other', other=b'')
        whole = build([*text('M/romfs/a', method=8), Entry(b'M/romfs/b', b'hello', big=True)], zip64_end=True)
        for n in range(len(whole)):
            yield Case('cut', whole[:n])
        for depth in (180, 200, 230, 260, 300):
            name = 'romfs/' + '/'.join(['d' * 19] * (depth // 20)) + '/a'
            yield Case('long path', build(text(name)), 'install,replace')

    def entries(self, rnd):
        names = list(rnd.choice(list(GOOD.values())[:-3])) if rnd.random() < 0.5 else []
        above = ['', '', 'Pack', 'Cool Mod v2', 'cool mod V2', 'Мод', 'мод', 'SD', 'a/b', 'M', 'm', 'release',
                 '__MACOSX']
        roots = ['romfs', 'romfs', 'RomFS', 'exefs', 'romfslite', f'contents/{OURS}/romfs', f'{OURS.lower()}/exefs',
                 f'atmosphere/contents/{OURS}/romfs', 'atmosphere/exefs_patches/p', f'{OTHER}/romfs', 'text']
        inside = ['', '', 'a', 'A', 'b/c', 'файлы', 'Файлы', 'romfs', 'exefs', 'message/dat']
        leaves = ['a', 'A', 'b.bin', 'B.BIN', 'main', 'x.ips', 'файл', 'ФАЙЛ', 'c', 'd', 'run.exe', '.DS_Store',
                  'e.sh', '']
        few = [rnd.choice(above) for _ in range(rnd.randint(1, 3))]
        for _ in range(rnd.randint(0, 12)):
            parts = [rnd.choice(few), rnd.choice(roots), rnd.choice(inside), rnd.choice(leaves)]
            leaf = parts[3] + str(rnd.randrange(20)) if parts[3] else ''
            names.append('/'.join(p for p in parts[:3] if p) + '/' + leaf)
        out = []
        for name in dict.fromkeys(names) if rnd.random() < 0.8 else names:
            data = rnd.choice([b'', b'1', b'text ' * rnd.randrange(300), rnd.randbytes(rnd.randrange(400))])
            if rnd.random() < 0.02:
                data = rnd.randbytes(rnd.randrange(50000)) * 3
            e = Entry(name.encode(), data, rnd.choice([0, 8]), big=rnd.random() < 0.1)
            if rnd.random() < 0.06:
                e.packed, e.data = sparse_block(rnd)
                e.method = 8
            elif e.method == 8 and rnd.random() < 0.05:
                e.packed = deflate(data, rnd.choice([0, 1, 9]))
            out.append(e)
        return out

    def spoil(self, rnd, entries):
        for _ in range(rnd.choice([1, 1, 2])):
            e = replace(rnd.choice(entries)) if entries else Entry(b'romfs/a', b'1')
            kind = rnd.randrange(9)
            if kind <= 1:
                e.name = rnd.choice(HOSTILE).encode()
            elif kind == 2:
                e.name = rnd.choice(CODE_PAGES + NOT_UNICODE)
            elif kind == 3:
                e.name = e.name.swapcase()
            elif kind == 4:
                e.name = e.name + b'/x' if rnd.random() < 0.5 else e.name.rpartition(b'/')[0]
            elif kind == 5:
                e.made_by, e.attributes = rnd.choice([3, 19, 0]), 0o120777 << 16
            elif kind == 6:
                e.flags = rnd.choice([1, 0x800, 9])
            elif kind == 7:
                e.method = rnd.choice([1, 9, 12, 14, 93, 99])
            else:
                e.unpacked = rnd.choice([0, 1, len(e.data) + 1, FULL - 1, 17 << 30, rnd.randrange(1000)])
            entries.insert(rnd.randint(0, len(entries)), e)
        return entries

    def random(self, i):
        rnd = random.Random(f'{self.seed} {i}')
        entries = self.entries(rnd)
        how = rnd.random()
        kind = 'random, well-formed' if how < 0.4 else 'random, hostile' if how < 0.6 else 'random, damaged'
        if kind == 'random, hostile' or how > 0.9:
            entries = self.spoil(rnd, entries)
        b = build(entries, rnd.random() < 0.15, b'c' * rnd.choice([0, 0, 0, 5]))
        if kind == 'random, damaged':
            b = damaged(rnd, b)
        c = Case(kind, b, rnd.choice(ACTIONS))
        c.other = build(self.entries(rnd)) if rnd.random() < 0.5 else damaged(rnd, b)
        if rnd.random() < 0.35:
            c.disk = rnd.choice(DISKS + (LINKS if self.links else []))
            c.read_only = rnd.random() < 0.1
        if rnd.random() < 0.05:
            c.file = rnd.choice(FILES)
        return c


# ---- running and comparing

def lay_out(folder, case):
    """The folders a run starts from: the archive, a second one, and what is on the disk already."""
    folder.mkdir(parents=True)
    if case.archive is not None:
        (folder / case.file).write_bytes(case.archive)
    if case.other:
        (folder / 'second.zip').write_bytes(case.other)
    for name, what in case.disk.items():
        p = folder / name
        p.parent.mkdir(parents=True, exist_ok=True)
        if what is None:
            p.mkdir(exist_ok=True)
        elif isinstance(what, tuple):
            p.symlink_to(what[1])
        else:
            p.write_bytes(what)
            if case.read_only:
                p.chmod(0o444)


def remove(folder):
    """shutil.rmtree, which on Windows stops at a read-only file."""
    if os.name == 'nt':
        for f in folder.rglob('*'):
            if f.is_file() and not f.is_symlink():
                f.chmod(0o666)
    shutil.rmtree(folder)


def tree(folder):
    """Every name below folder: what a file holds, where a link points, None for a folder."""
    out, todo = {}, [os.fsencode(folder)]
    while todo:
        for e in os.scandir(todo.pop()):
            rel = os.path.relpath(e.path, os.fsencode(folder))
            if e.is_symlink():
                out[rel] = ('link', os.readlink(e.path))
            elif e.is_dir():
                out[rel] = None
                todo.append(e.path)
            else:
                with open(e.path, 'rb') as f:
                    out[rel] = f.read()
    return out


def looks_like_utf8_and_is_not(b):
    """An entry has a name the C++ code takes for UTF-8 though it is none; Rust refuses it (docs in modzip.rs)."""
    shape = re.compile(rb'(?:[\0-\x7f]|[\xc0-\xdf][\x80-\xbf]|[\xe0-\xef][\x80-\xbf]{2}|[\xf0-\xf7][\x80-\xbf]{3})*')
    for at in (m.start() for m in re.finditer(re.escape(b'PK\1\2'), b or b'')):
        name = b[at + 46:at + 46 + int.from_bytes(b[at + 28:at + 30], 'little')]
        try:
            name.decode()
        except UnicodeDecodeError:
            if shape.fullmatch(name):
                return True
    return False


class Run:
    def __init__(self, args, work):
        self.args, self.work = args, work
        self.windows = args.run_with is not None or os.name == 'nt'
        self.exe = {}
        self.known = collections.Counter()
        self.status = collections.Counter()
        self.kinds = collections.Counter()

    def build(self):
        a = self.args
        own = [LAUNCHER / 'mods/mod_install.cpp', LAUNCHER / 'mods/mod_zip.cpp', LAUNCHER / 'slots/zip.cpp']
        flags = ['-std=c++17', '-O2', '-Wall', '-Wno-unused-function', *a.flags.split()]
        for side, cxx, more in (
                ('cpp', a.old_cxx or a.cxx, [*own, *a.old_flags.split(), *(['-luser32'] if self.windows else [])]),
                ('rust', a.cxx, [LAUNCHER / 'rust/mods_rs.cpp', a.lib, *a.link.split()])):
            exe = self.exe[side] = self.work / f'{side}.exe'
            subprocess.run([cxx, *flags, RUST / 'parity/mods_batch.cpp', *more, '-o', exe], check=True)

    def path(self, p):
        return 'Z:' + str(p).replace('/', '\\') if self.args.run_with else str(p)

    def batch(self, number, cases):
        """Runs the cases on both sides. Returns (case, what differs) for the first difference, or None."""
        base = self.work / f'batch{number}'
        runs = {}
        for side in ('cpp', 'rust'):
            jobs = []
            for i, c in enumerate(cases):
                at = base / side / str(i)
                lay_out(at, c)
                row = [i, self.path(at / c.file), self.path(at / 'mods'), c.actions, self.path(at / 'second.zip')]
                jobs.append('\t'.join(map(str, row)) + '\n')
            (base / f'{side}.txt').write_text(''.join(jobs), encoding='utf-8', newline='')
            cmd = [*(self.args.run_with or '').split(), str(self.exe[side]), str(base / f'{side}.txt')]
            runs[side] = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=open(base / f'{side}.err', 'wb'))
        out = {side: self.read(runs[side].communicate()[0], base / side) for side in runs}
        codes = {side: p.returncode for side, p in runs.items()}
        for i, c in enumerate(cases):
            old, new = out['cpp'].get(str(i), []), out['rust'].get(str(i), [])
            trees = [tree(base / side / str(i)) for side in ('cpp', 'rust')]
            for t in trees:
                t.pop(os.fsencode(c.file), None), t.pop(b'second.zip', None)
            what = self.compare(c, old, new, *trees, self.path(base / 'rust' / str(i)))
            if what:
                return c, what
        for side, code in codes.items():
            if code:
                err = (base / f'{side}.err').read_text(errors='replace')
                return cases[max(map(int, out[side]), default=0)], [f'{side}: exit code {code}', err[-6000:]]
        remove(base)
        return None

    def read(self, raw, base):
        """The printed lines of every case, with the run's own folder taken out of the paths."""
        own = [str(base).replace('\\', '/')]
        own += [('Z:' + own[0]).replace('/', r'\x5c'), str(base).replace('\\', r'\x5c')]   # under Wine, on Windows
        out, lines = {}, None
        for line in raw.decode('utf-8', 'surrogateescape').replace('\r\n', '\n').split('\n')[:-1]:
            if line.startswith('== '):
                lines = out[line[3:]] = []
            else:
                for p in own:
                    line = line.replace(p, '<run>')
                lines.append(line)
        return out

    def compare(self, c, old, new, old_tree, new_tree, folder):
        self.kinds[c.kind] += 1
        pair = [next((x.split('|')[0] for x in reversed(lines) if x.startswith(('apply', 'probe', 'recover'))), 'none')
                for lines in (old, new)]
        # bytes counted before a failure: Rust refuses a match past the end of a file before it writes the match's start

        def without_failed_counts(lines):
            return [x for i, x in enumerate(lines) if not (x.startswith('done') and not re.match(
                r'apply (ok|cancelled)', lines[i - 1]))]
        if old != new and without_failed_counts(old) == without_failed_counts(new):
            self.known['bytes counted before a failure'] += 1
            old = new
        if old != new or old_tree != new_tree:
            bad = [looks_like_utf8_and_is_not(b) for b in (c.archive, c.other if 'other' in c.actions else b'')]
            if any(bad) and any('unsafe' in x and '\ufffd' in x for x in new):
                self.known['a name that is not Unicode, refused by Rust'] += 1
                return None
            # Wine opens longer paths; Windows does not for programs like the launcher and the game
            far = 247 - 1 - len(folder.encode('utf-16-le')) // 2
            if self.windows and any(len(os.fsdecode(n).encode('utf-16-le')) // 2 > far for n in old_tree) and any(
                    x.startswith('apply write_failed') for x in new):
                self.known['a path longer than the game can open, refused by Rust'] += 1
                return None
            # both stop there on Windows, the C++ code after it made the mods folder
            if self.windows and old == new and old_tree == {**new_tree, b'mods': None} and any(
                    x.startswith('apply write_failed') for x in new):
                self.known['an empty mods folder left by C++ after a path that is too long'] += 1
                return None
            diff = [f'- {x}' for x in old if x not in new] + [f'+ {x}' for x in new if x not in old]
            names = sorted(n for n in {*old_tree, *new_tree} if old_tree.get(n, 0) != new_tree.get(n, 0))
            for n in names[:20]:
                was, now = (str(t.get(n, 'nothing'))[:80] for t in (old_tree, new_tree))
                diff.append(f'tree {n!r}: {was} / {now}')
            return diff or [f'the order of lines: {old} / {new}']
        self.status[pair[0]] += 1
        return None


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('count', nargs='?', type=int, default=20000)
    p.add_argument('seed', nargs='?', default='1')
    p.add_argument('--cxx', default=shutil.which('clang++') or 'g++')
    p.add_argument('--flags', default='', help='for both programs')
    p.add_argument('--old-cxx', help='another compiler for the C++ installer, as for a sanitizer')
    p.add_argument('--old-flags', default='')
    p.add_argument('--lib', type=Path, default=RUST / 'target/release/liblumen_launcher.a')
    p.add_argument('--link', default='-lpthread -ldl', help='libraries the Rust library needs')
    p.add_argument('--run-with', help='starts the programs, as wine')
    p.add_argument('--work', type=Path, help='where to put the folders (default: a new temporary folder)')
    p.add_argument('--jobs', type=int, default=os.cpu_count())
    p.add_argument('--batch', type=int, default=250)
    a = p.parse_args()
    sys.stdout.reconfigure(errors='backslashreplace')
    work = Path(tempfile.mkdtemp(prefix='mods-parity-', dir=a.work)).resolve()
    run = Run(a, work)
    run.build()
    maker = Maker(a.seed, links=not run.windows, windows=run.windows)
    cases = [*maker.fixed(), *range(a.count)]
    batches = [cases[i:i + a.batch] for i in range(0, len(cases), a.batch)]

    def one(n):
        return run.batch(n, [c if isinstance(c, Case) else maker.random(c) for c in batches[n]])

    with concurrent.futures.ThreadPoolExecutor(a.jobs) as pool:
        for found in pool.map(one, range(len(batches))):
            if not found:
                continue
            pool.shutdown(wait=True, cancel_futures=True)
            case, what = found
            keep = Path(tempfile.mkdtemp(prefix='mods-parity-case-'))
            for side in ('cpp', 'rust'):
                lay_out(keep / side, case)
                shutil.copy(run.exe[side], keep / f'{side}.exe')
                row = ['0', run.path(keep / side / case.file), run.path(keep / side / 'mods'), case.actions,
                       run.path(keep / side / 'second.zip')]
                (keep / f'{side}.txt').write_text('\t'.join(row) + '\n', encoding='utf-8', newline='')
            (keep / 'case.json').write_text(json.dumps({'kind': case.kind, 'actions': case.actions, 'file': case.file,
                                                        'disk': repr(case.disk)}, ensure_ascii=False, indent=1))
            print(f'mods_parity: DIFFERENCE, C++ (-) and Rust (+), in a case of kind "{case.kind}", {case.actions}, '
                  f'disk {case.disk}')
            print(*what, sep='\n')
            print(f'kept in {keep}: run cpp.exe cpp.txt and rust.exe rust.txt there')
            shutil.rmtree(work, ignore_errors=True)
            return 1
    shutil.rmtree(work, ignore_errors=True)
    print(f'mods_parity: same: {len(cases)} archives ({len(cases) - a.count} fixed, {a.count} random, seed {a.seed})')
    print('  last status:', ', '.join(f'{k} {n}' for k, n in run.status.most_common()))
    print('  kinds:', ', '.join(f'{k} {n}' for k, n in run.kinds.most_common()))
    print('  known differences:', ', '.join(f'{k}: {n}' for k, n in run.known.items()) or 'none')
    return 0


if __name__ == '__main__':
    sys.exit(main())
