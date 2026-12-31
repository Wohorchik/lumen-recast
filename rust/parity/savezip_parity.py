"""Archives for savezip_parity.cpp (the save importer's ZIP code and the check of a save, C++ against Rust): builds the
program, writes the corpus and runs it.

    python rust/parity/savezip_parity.py [count] [seed] [--cxx clang++] [--lib .../liblumen_launcher.a]
"""
import argparse
import random
import shlex
import struct
import subprocess
import sys
import tempfile
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from mods_parity import Entry, build  # noqa: E402

HERE = Path(__file__).resolve().parent
NAMES = [b'save/main', b'save/backup', b'main', 'сейв/имя.bin'.encode(), b'a/b/c/d', b'manifest.json', b'x' * 200, b'dir\\file',
         b'a//b', b'\xcf\xf0\xe8\xe2\xe5\xf2', b'.hidden', b'nul-like']
BAD_NAMES = [b'../up', b'a/../../b', b'/abs', b'\\abs', b'C:/x', b'a:stream', b'CON', b'con.txt', b'aux/x', b'com1', b'LPT9.log',
             b'end.', b'end ', b'x' * 201, b'/'.join([b'd'] * 17), b'./x', b'', b'nul .txt', b'\x80\x81', b'\xed\xa0\x80']


def content(r):
    kind = r.randrange(5)
    n = r.choice([0, 1, 5, 300, 5000, 40000, 200000 if r.random() < .1 else 700])
    if kind == 0:
        return r.randbytes(n)
    if kind == 1:
        return bytes(r.choices(range(97, 97 + r.randrange(1, 26)), k=n))
    if kind == 2:   # long and far matches
        piece = r.randbytes(r.choice([1, 3, 700, 20000]))
        return (piece + r.randbytes(r.randrange(40)) + piece * 20)[:n]
    return bytes(r.randrange(4) for _ in range(min(n, 5000))) if kind == 3 else b'\0' * n


def squeeze(r, data):
    c = zlib.compressobj(r.randrange(10), zlib.DEFLATED, -15, r.randrange(1, 10),
                         r.choice([zlib.Z_DEFAULT_STRATEGY, zlib.Z_FIXED, zlib.Z_HUFFMAN_ONLY, zlib.Z_RLE, zlib.Z_FILTERED]))
    out, at = b'', 0
    while at < len(data):   # flushes end blocks early, so streams hold several, empty stored ones too
        step = r.choice([len(data), 100, 5000])
        out += c.compress(data[at:at + step])
        at += step
        if r.random() < .2:
            out += c.flush(r.choice([zlib.Z_SYNC_FLUSH, zlib.Z_FULL_FLUSH]))
    return out + c.flush()


class BitWriter:
    def __init__(self):
        self.v, self.n = 0, 0

    def put(self, v, n):
        self.v |= (v & (1 << n) - 1) << self.n
        self.n += n

    def bytes(self):
        return self.v.to_bytes((self.n + 7) // 8, 'little')


def odd_codes(r):
    """A dynamic block with code lengths of no packer: incomplete, single, empty or too many codes, then random bits."""
    b = BitWriter()
    b.put(1, 1), b.put(2, 2)
    lit, dist = r.choice([257, 260, 286, 287, 288]), r.choice([1, 2, 30, 31, 32])
    b.put(lit - 257, 5), b.put(dist - 1, 5), b.put(15, 4)
    order = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15]
    if r.random() < .8:   # a complete code of the lengths 0, 1, 2 and 18, so the two alphabets below are what is written
        lens = {0: 2, 1: 2, 2: 2, 18: 2}
        codes = {0: 0, 1: 1, 2: 2, 18: 3}
    else:
        lens = {k: r.randrange(8) for k in r.sample(range(19), r.randrange(1, 6))}
        codes = {}
    for k in order:
        b.put(lens.get(k, 0), 3)

    def sym(k, extra=0, bits=0):
        b.put(int(f'{codes[k]:02b}'[::-1], 2), 2), b.put(extra, bits)
    if codes:
        for n in (lit, dist):
            used = set(r.sample(range(n), min(n, r.choice([0, 1, 1, 2, 3, 4])))) | ({256} if n == lit and r.random() < .95 else set())
            at = 0
            while at < n:
                if at in used:
                    sym(r.choice([1, 2]))
                    at += 1
                    continue
                gap = next((k for k in range(at, n) if k in used), n) - at
                if gap >= 11:
                    gap = min(gap, 138)
                    sym(18, gap - 11, 7)
                else:
                    gap = 1
                    sym(0)
                at += gap
    b.put(r.getrandbits(400), 400)
    return b.bytes()


def archive(r):
    entries = []
    for _ in range(r.choice([0, 1, 1, 2, 3, 6])):
        name = r.choice(BAD_NAMES if r.random() < .06 else NAMES)
        if r.random() < .5:
            name += b'%d' % r.randrange(1000)
        elif r.random() < .1:
            name += b'/'
        e = Entry(name, b'' if name.endswith(b'/') else content(r))
        if r.random() < .7:
            e.method = 8
            e.packed = squeeze(r, e.data)
            k = r.random()
            if k < .05:
                e.packed = odd_codes(r)
                e.unpacked = r.choice([0, 1, 5, 100, 1000])
            elif k < .1 and e.packed:
                p = bytearray(e.packed)
                for _ in range(r.randrange(1, 4)):
                    p[r.randrange(min(len(p), 80))] ^= 1 << r.randrange(8)
                e.packed = bytes(p)
            elif k < .13:
                e.packed += r.randbytes(5)
        k = r.random()
        if k < .02:
            e.method = r.choice([1, 6, 9, 12, 99])
        elif k < .04:
            e.flags |= 1
        elif k < .06:
            e.made_by, e.attributes = 3, 0xA1FF0000
        elif k < .08:
            e.crc = r.getrandbits(32)
        elif k < .1:
            e.unpacked = r.choice([0, len(e.data) + 1, max(0, len(e.data) - 1), 0xFFFFFFFF, 257 << 20])
        elif k < .11:
            e.offset = r.choice([0, 10**6, 0xFFFFFFFF, 0xFFFFFFE0])
        elif k < .15:
            e.extra, e.comment, e.local_extra = r.randbytes(9), r.randbytes(5), r.randbytes(7)
        entries.append(e)
    z = build(entries, comment=r.randbytes(r.choice([0, 0, 0, 5, 3000])), prefix=r.randbytes(r.choice([0, 0, 0, 100])))
    k = r.random()
    if k < .1:
        z = z[:r.randrange(len(z) + 1)]
    elif k < .3:
        z = bytearray(z)
        tail = min(len(z), 200)
        for _ in range(r.randrange(1, 4)):   # the directory and the end record are at the back
            at = len(z) - 1 - r.randrange(tail) if r.random() < .7 else r.randrange(len(z))
            z[at] = r.choice([0, 0xFF, r.randrange(256), z[at] ^ 1])
    return bytes(z)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument('count', nargs='?', type=int, default=20000)
    p.add_argument('seed', nargs='?', type=int, default=1)
    p.add_argument('--cxx', default='clang++')
    p.add_argument('--flags', default='')
    p.add_argument('--lib', type=Path, default=HERE.parent / 'target/release/liblumen_launcher.a')
    p.add_argument('--link', default='-lpthread -ldl')
    p.add_argument('--run-with', default='')
    a = p.parse_args()
    bridge = HERE.parents[1] / 'launcher-lumen' / 'rust'
    with tempfile.TemporaryDirectory(prefix='savezip-') as tmp:
        exe = Path(tmp) / 'savezip_parity.exe'
        subprocess.run([*shlex.split(a.cxx), '-std=c++17', '-O2', '-Wall', *shlex.split(a.flags), str(HERE / 'savezip_parity.cpp'),
                        str(bridge / 'zip_rs.cpp'), str(bridge / 'za_check_rs.cpp'), str(a.lib), *shlex.split(a.link), '-o', str(exe)],
                       check=True)
        r = random.Random(a.seed)
        with open(Path(tmp) / 'corpus', 'wb') as f:
            for _ in range(a.count):
                z = archive(r)
                f.write(struct.pack('<I', len(z)) + z)
        code = subprocess.run([*shlex.split(a.run_with), str(exe), 'corpus', 'work', str(a.count * 5), str(a.seed)], cwd=tmp).returncode
        odd = Path(tmp) / 'work' / 'different.zip'
        if odd.is_file():
            kept = Path(f'savezip-different-{a.seed}.zip')
            kept.write_bytes(odd.read_bytes())
            print('kept', kept)
        sys.exit(1 if code else 0)


if __name__ == '__main__':
    main()
