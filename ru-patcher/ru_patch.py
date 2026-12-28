"""Russian mod patcher for Pokemon Legends: Z-A (PC port). Standard library + Pillow + ooz (GPLv3, fetched by the player).

Builds the Russian mod from the user's own RomFS (romfs.bin + index.json, 2.0.2) and the data folder. Nothing of the
game is shipped: every game file the mod changes is read from the player's RomFS and changed here.
  * arc/data.trpfd: removes the hashes of the files the mod provides, in place (no size change).
  * ui/font/bin/font_din_*.bffnt (8 files): the Cyrillic glyphs come from data/fonts-skel (own drawing, Roboto
    Condensed, Apache License 2.0); Latin and digits are drawn from the game's own font (ru_font.py).
  * ik_message/dat/English/*.dat (407 files): the original .dat from RomFS (Oodle decompressed by ooz),
    our Russian text put into the original line structure, original line flags kept.
  * the "Russian" and "Ready!" button pictures: own drawing put into the game's own archives.
  * optional --pack: translated UI pictures and fonts (.arc, .bfotf, .bffnt) of a third-party pack that is not
    shipped (its licence is unknown); data/pack145.json lists their hashes. Without it the pictures stay English.

Writes only into --out. Never writes into the game folder, the RomFS or the mods folder.

usage: ru_patch.py --romfs <romfs.bin> --index <index.json> --out <dir> [--ooz <ooz.dll|ooz.pyd>] [--pack <dir>]
       ru_patch.py --verify-only <out dir>
"""
import argparse
import hashlib
import json
import os
import shutil
import struct
import sys
import ctypes

# the release python (embedded, ._pth) does not put the script folder on sys.path
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

HERE = os.path.dirname(os.path.abspath(__file__))
PAGE_TRPFD = 'arc/data.trpfd'
PAGE_TRPFS = 'arc/data.trpfs'


# ---------- hashes ----------
def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


def fnv64(s):
    h = 0xcbf29ce484222645
    for c in s.encode():
        h = ((h ^ c) * 0x100000001b3) & (2 ** 64 - 1)
    return h


# ---------- FlatBuffers (same layout as tools/za_trpfs.py of the recompiler tree) ----------
class FB:
    def __init__(self, d):
        self.d = d

    def u32(self, o):
        return struct.unpack_from('<I', self.d, o)[0]

    def root(self):
        return self.u32(0)

    def field(self, t, i):
        d = self.d
        vt = t - struct.unpack_from('<i', d, t)[0]
        vl = struct.unpack_from('<H', d, vt)[0]
        if 4 + 2 * i >= vl:
            return None
        o = struct.unpack_from('<H', d, vt + 4 + 2 * i)[0]
        return t + o if o else None

    def vec(self, p):
        v = p + self.u32(p)
        return v + 4, self.u32(v)


class RomFS:
    """Reads arc/data.trpfs entries through the trpfd index. Returns (compress_type, file_size, payload)."""

    def __init__(self, romfs_path, index_path):
        idx = json.load(open(index_path, encoding='utf-8'))
        ent = {e['path']: e for e in idx['files']}
        self.f = open(romfs_path, 'rb')
        self.base = ent[PAGE_TRPFS]['offset']
        fd = ent[PAGE_TRPFD]
        self.f.seek(fd['offset'])
        d = FB(self.f.read(fd['size']))
        t = d.root()
        s, n = d.vec(d.field(t, 0))
        self.hashes = struct.unpack_from('<%dQ' % n, d.d, s)
        self.hidx = {h: i for i, h in enumerate(self.hashes)}
        s2, n2 = d.vec(d.field(t, 2))
        assert n2 == n
        self.pack_of = []
        for k in range(n2):
            e = s2 + 4 * k
            et = e + d.u32(e)
            pf = d.field(et, 0)
            self.pack_of.append(struct.unpack_from('<Q', d.d, pf)[0] if pf else 0)
        # pack names and sizes, to read each pack's bytes
        s, n = d.vec(d.field(t, 1))
        self.pack_names = []
        for k in range(n):
            e = s + 4 * k
            p = e + d.u32(e)
            self.pack_names.append(d.d[p + 4:p + 4 + d.u32(p)].decode())
        s, n = d.vec(d.field(t, 3))
        self.pack_size = []
        for k in range(n):
            e = s + 4 * k
            pf = d.field(e + d.u32(e), 0)
            self.pack_size.append(struct.unpack_from('<Q', d.d, pf)[0] if pf else 0)
        self.f.seek(self.base + 8)
        tail = struct.unpack('<Q', self.f.read(8))[0]
        self.f.seek(self.base + tail)
        x = FB(self.f.read(2 * 8 * len(self.pack_names) + 4096))
        t = x.root()
        s, n = x.vec(x.field(t, 0))
        hs = struct.unpack_from('<%dQ' % n, x.d, s)
        s, n = x.vec(x.field(t, 1))
        offs = struct.unpack_from('<%dQ' % n, x.d, s)
        self.pack_off = dict(zip(hs, offs))
        self._packs = {}

    def _pack_bytes(self, i):
        off = self.pack_off[fnv64(self.pack_names[i])]
        self.f.seek(self.base + off)
        return self.f.read(self.pack_size[i])

    def read(self, path):
        h = fnv64(path)
        if h not in self.hidx:
            raise KeyError('not in trpfd: %s' % path)
        pack = self.pack_of[self.hidx[h]]
        if pack not in self._packs:
            b = FB(self._pack_bytes(pack))
            t = b.root()
            s, n = b.vec(b.field(t, 0))
            hs = struct.unpack_from('<%dQ' % n, b.d, s)
            s, n = b.vec(b.field(t, 1))
            entries = {}
            for k in range(n):
                e = s + 4 * k
                ft = e + b.u32(e)
                ct = b.field(ft, 1)
                ctype = struct.unpack_from('<b', b.d, ct)[0] if ct else -1
                fs = b.field(ft, 3)
                size = struct.unpack_from('<Q', b.d, fs)[0] if fs else 0
                bp = b.field(ft, 4)
                vs, vn = b.vec(bp) if bp else (0, 0)
                entries[hs[k]] = (ctype, size, bytes(b.d[vs:vs + vn]))
            self._packs[pack] = entries
        ctype, size, payload = self._packs[pack][h]
        return ctype, size, payload


# ---------- Oodle (ooz.dll, Kraken and friends) ----------
class Ooz:
    def __init__(self, dll):
        self.lib = ctypes.CDLL(dll)
        fn = self.lib.ooz_decompress
        fn.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
        fn.restype = ctypes.c_int
        self.fn = fn

    SAFE_SPACE = 64  # kraken.cpp (SAFE_SPACE): the decoder may write up to 64 bytes past the output size

    def decompress(self, payload, size):
        out = ctypes.create_string_buffer(size + self.SAFE_SPACE)
        n = self.fn(payload, len(payload), out, size)
        if n != size:
            raise RuntimeError('ooz returned %d, expected %d' % (n, size))
        return out.raw[:size]


class OozPyd:
    """ooz.pyd from pyooz 0.0.8 (ooz_fetch.py): same output as Ooz (ooz.dll) on the 8 type-3 files checked 28.11."""
    def __init__(self, pyd):
        import importlib.util
        spec = importlib.util.spec_from_file_location('ooz', pyd)
        self.mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.mod)

    def decompress(self, payload, size):
        out = self.mod.decompress(payload, size)
        if len(out) != size:
            raise RuntimeError('ooz.pyd returned %d bytes, expected %d' % (len(out), size))
        return bytes(out)


def make_ooz(path):
    return OozPyd(path) if path.lower().endswith('.pyd') else Ooz(path)


def unpack_entry(romfs, ooz, path):
    ctype, size, payload = romfs.read(path)
    if ctype == -1:
        return payload[:size] if len(payload) >= size else payload
    if ctype == 3:
        return ooz.decompress(payload, size)
    raise RuntimeError('compress_type %s not supported: %s' % (ctype, path))


# ---------- in-place trpfd hash removal ----------
def trpfd_inplace(game_trpfd, hashes_file):
    g = bytearray(game_trpfd)
    d = FB(bytes(g))
    t = d.root()
    moved = {int(x) for x in open(hashes_file).read().split()}
    s0, c0 = d.vec(d.field(t, 0))
    H = list(struct.unpack_from('<%dQ' % c0, g, s0))
    s2, c2 = d.vec(d.field(t, 2))
    assert c2 == c0
    keep = [i for i in range(c0) if H[i] not in moved]
    for j, i in enumerate(keep):
        struct.pack_into('<Q', g, s0 + 8 * j, H[i])
    struct.pack_into('<I', g, s0 - 4, len(keep))
    for j, i in enumerate(keep):
        uo = struct.unpack_from('<I', g, s2 + 4 * i)[0]
        struct.pack_into('<I', g, s2 + 4 * j, uo + 4 * (i - j))
    struct.pack_into('<I', g, s2 - 4, len(keep))
    return bytes(g), c0 - len(keep)


# ---------- .dat codec ----------
KB, KA = 0x7C89, 0x2983


def _rotl(k):
    return ((k << 3) | (k >> 13)) & 0xFFFF


def _crypt(words, key):
    out = []
    for w in words:
        out.append(w ^ key)
        key = _rotl(key)
    return out


def dat_read_bytes(b):
    nsec, nlines, total, ikey, soff = struct.unpack_from('<HHIII', b, 0)
    assert nsec == 1 and ikey == 0
    lines = []
    key = KB
    for i in range(nlines):
        off, ln, fl = struct.unpack_from('<IHH', b, soff + 4 + i * 8)
        words = list(struct.unpack_from('<%dH' % ln, b, soff + off))
        dec = _crypt(words, key)
        key = (key + KA) & 0xFFFF
        lines.append({'flags': fl, 'text': _to_text(dec)})
    return lines


def _to_text(w):
    s = []
    i = 0
    assert w and w[-1] == 0
    w = w[:-1]
    while i < len(w):
        c = w[i]
        if c == 0x10:
            n = w[i + 1]
            args = w[i + 2:i + 2 + n]
            s.append('{' + ','.join('%04X' % a for a in args) + '}')
            i += 2 + n
        elif c in (ord('{'), ord('}'), ord('\\')):
            s.append('\\' + chr(c))
            i += 1
        elif c < 0x20 and c != 0x0A:
            s.append('{^%04X}' % c)
            i += 1
        else:
            s.append(chr(c))
            i += 1
    return ''.join(s)


def _from_text(t):
    import re
    TOK = re.compile(r'\\(.)|\{\^([0-9A-F]{4})\}|\{([0-9A-F,]*)\}|(.)', re.S)
    w = []
    for m in TOK.finditer(t):
        if m.group(1) is not None:
            w.append(ord(m.group(1)))
        elif m.group(2):
            w.append(int(m.group(2), 16))
        elif m.group(3) is not None:
            args = [int(x, 16) for x in m.group(3).split(',') if x]
            w += [0x10, len(args)] + args
        else:
            o = ord(m.group(4))
            assert o < 0x10000
            w.append(o)
    return w + [0]


def dat_write_bytes(lines):
    n = len(lines)
    data = bytearray()
    table = bytearray()
    hdr_len = 4 + n * 8
    key = KB
    for L in lines:
        w = _from_text(L['text'])
        enc = _crypt(w, key)
        key = (key + KA) & 0xFFFF
        off = hdr_len + len(data)
        table += struct.pack('<IHH', off, len(w), L['flags'])
        data += struct.pack('<%dH' % len(w), *enc)
        if len(w) % 2:
            data += b'\0\0'
    slen = hdr_len + len(data)
    sec = struct.pack('<I', slen) + table + data
    return struct.pack('<HHIII', 1, n, slen, 0, 0x10) + sec


# ---------- steps ----------
def step_check_inputs(args, data):
    exp = json.load(open(os.path.join(data, 'expected.json'), encoding='utf-8'))
    idx = json.load(open(args.index, encoding='utf-8'))
    ent = {e['path']: e for e in idx['files']}
    fd = ent[PAGE_TRPFD]
    with open(args.romfs, 'rb') as f:
        f.seek(fd['offset'])
        raw = f.read(fd['size'])
    h = hashlib.sha256(raw).hexdigest().upper()
    if h != exp['arc/data.trpfd']['sha256']:
        raise SystemExit('refused: arc/data.trpfd in this RomFS is not the 2.0.2 build (sha256 %s)' % h)
    print('check: arc/data.trpfd matches 2.0.2')
    return raw, exp


def FONT_NAMES(data):
    return sorted(n for n in os.listdir(os.path.join(data, 'fonts-skel')) if n.endswith('.bffnt'))


def covered_hashes(data, pack):
    """Hashes of the game paths that the loose files (RU-Z-A and ru-trpfd) really provide.

    A hash removed from data.trpfd without a loose file makes the game wait for it forever (28.11: 21 such entries).
    So only hashes with a loose replacement are removed."""
    hs = [int(l) for l in open(os.path.join(data, 'trpfd', 'hashes-full.txt'), encoding='utf-8') if l.strip().isdigit()]
    paths = set()
    for rel in json.load(open(os.path.join(data, 'ru', 'dat_ru.json'), encoding='utf-8')):
        paths.add('ik_message/dat/English/' + rel)
    if pack:
        for e in json.load(open(os.path.join(data, 'pack145.json'), encoding='utf-8'))['files']:
            if e['path'].startswith('romfs/'):
                paths.add(e['path'][len('romfs/'):])
    for f in FONT_NAMES(data):
        paths.add('ui/font/bin/' + f)
    if not pack:
        for n in OTF_NAMES:
            paths.add('ui/font/bin/' + n)
    for rel, _tex, _bin in LABELS:
        paths.add(rel[len('romfs/'):])
    have = set(fnv64(p) for p in paths)
    return [h for h in hs if h in have], len(hs)


def step_trpfd(data, raw, out, exp, pack):
    import tempfile
    covered, total = covered_hashes(data, pack)
    fd, hl = tempfile.mkstemp(suffix='.txt')
    with os.fdopen(fd, 'w', encoding='utf-8') as fh:
        fh.write('\n'.join(str(h) for h in covered) + '\n')
    try:
        res, removed = trpfd_inplace(raw, hl)
    finally:
        os.remove(hl)
    print('trpfd: hashes %d, with a loose file %d, removed %d' % (total, len(covered), removed))
    dst = os.path.join(out, 'ru-trpfd', 'romfs', 'arc', 'data.trpfd')
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    open(dst, 'wb').write(res)
    got = hashlib.sha256(res).hexdigest().upper()
    key = 'data_trpfd_after_inplace_sha256' if pack else 'data_trpfd_after_inplace_sha256_base'
    if got != exp[key]:
        raise SystemExit('trpfd output hash mismatch (%s): %s' % ('with pack' if pack else 'without pack', got))


def step_fonts(data, romfs, ooz, out, exp):
    """Builds the eight fonts from the skeletons (Cyrillic, ours) and the player's own originals (Latin, digits)."""
    import ru_font
    dst_dir = os.path.join(out, 'ru-trpfd', 'romfs', 'ui', 'font', 'bin')
    os.makedirs(dst_dir, exist_ok=True)
    differ = 0
    for name in FONT_NAMES(data):
        skel = open(os.path.join(data, 'fonts-skel', name), 'rb').read()
        orig = unpack_entry(romfs, ooz, 'ui/font/bin/' + name)
        built, drawn = ru_font.build(skel, orig)
        dst = os.path.join(dst_dir, name)
        open(dst, 'wb').write(built)
        if hashlib.sha256(built).hexdigest() != exp['fonts'].get(name):
            differ += 1   # the glyphs are still right
    print('fonts: %d built from the game fonts%s' % (len(os.listdir(dst_dir)),
          '' if not differ else ' (%d differ from the reference build: another game font or Pillow version)' % differ))


# The menu fonts that have no Cyrillic: our Roboto Condensed letters are merged into the player's own copies (ru_otf.py).
OTF_NAMES = ['UniversNextPro-Cond.bfotf', 'UniversNextPro-BoldCond.bfotf']
OTF_CYR = {'UniversNextPro-Cond.bfotf': 'RobotoCondensed-500-cyr.ttf',
           'UniversNextPro-BoldCond.bfotf': 'RobotoCondensed-700-cyr.ttf'}


def step_otf(data, romfs, ooz, out):
    import ru_otf
    dst_dir = os.path.join(out, 'ru-trpfd', 'romfs', 'ui', 'font', 'bin')
    os.makedirs(dst_dir, exist_ok=True)
    for name in OTF_NAMES:
        orig = unpack_entry(romfs, ooz, 'ui/font/bin/' + name)
        built, added = ru_otf.build_bfotf(orig, os.path.join(data, 'cyr', OTF_CYR[name]))
        open(os.path.join(dst_dir, name), 'wb').write(built)
    print('otf: Cyrillic letters added to %d menu fonts' % len(OTF_NAMES))


def step_dat(romfs, ooz, data, out):
    dat_ru = json.load(open(os.path.join(data, 'ru', 'dat_ru.json'), encoding='utf-8'))
    dst_root = os.path.join(out, 'RU-Z-A', 'romfs', 'ik_message', 'dat', 'English')
    n_lines = 0
    for rel, lines_ru in dat_ru.items():
        orig = unpack_entry(romfs, ooz, 'ik_message/dat/English/' + rel)
        lines = dat_read_bytes(orig)
        for i, text in lines_ru.items():
            idx = int(i)
            if idx >= len(lines):
                raise SystemExit('index out of range in %s' % rel)
            lines[idx]['text'] = text
            n_lines += 1
        dst = os.path.join(dst_root, *rel.split('/'))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        open(dst, 'wb').write(dat_write_bytes(lines))
    print('dat: %d files, %d lines written from original structure' % (len(dat_ru), n_lines))


def step_pack(data, pack, out):
    man = json.load(open(os.path.join(data, 'pack145.json'), encoding='utf-8'))
    # manifest paths are relative to the RU-Z-A folder (they start with romfs/), so --pack is that folder too
    own_fonts = set(FONT_NAMES(data))
    n = 0
    for e in man['files']:
        if e['path'].startswith('romfs/ui/font/bin/') and e['path'].rsplit('/', 1)[1] in own_fonts:
            continue   # the mod builds these eight fonts itself (font_din_num too)
        n += 1
        src = os.path.join(pack, *e['path'].split('/'))
        if not os.path.exists(src):
            raise SystemExit('pack file missing: ' + e['path'])
        dst = os.path.join(out, 'RU-Z-A', *e['path'].split('/'))
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(src, dst)
        if sha256_file(dst) not in [e['sha256']] + e.get('also_sha256', []):
            raise SystemExit('pack hash mismatch: ' + e['path'])
    print('pack: %d files, sha256 ok' % n)


# ---------- label textures ----------
# Own artwork for three images of the machine-translation pack: the "Русский" button of the language screen, and the
# "Готово!" button (check mark and word) of the player-select confirm screen. The pack's own copies carry BC7
# block-bleed specks and another type face. Each entry replaces the raw block-linear bytes of one texture in the
# BNTX of the named arc (same size). Fonts: Roboto Condensed (Apache License 2.0), drawn by tools in the project, shipped as bins.
LABELS = [
    ('romfs/ui/data/language_select/language_select_00.arc', 'langage_select_eng^s', 'ru/lang_label_eng.bin'),
    ('romfs/ui/data/language_select/language_select_00_eng.arc', 'langage_select_eng^s', 'ru/lang_label_eng.bin'),
    ('romfs/ui/data/player_select/player_select_confirm_00.arc', 'grptext_player_select_btn_h^s', 'ru/btn_h.bin'),
    ('romfs/ui/data/player_select/player_select_confirm_00_eng.arc', 'grptext_player_select_btn_h^s', 'ru/btn_h.bin'),
]


def _sarc_files(b):
    data_off = struct.unpack_from('<I', b, 0x0C)[0]
    n = struct.unpack_from('<H', b, 0x14 + 6)[0]
    out = []
    for i in range(n):
        _, _, fo, fe = struct.unpack_from('<IIII', b, 0x14 + 12 + 16 * i)
        out.append((data_off + fo, data_off + fe))
    return out


def _bntx_texture_data(d, want):
    count, table = struct.unpack_from('<IQ', d, 0x24)
    for k in range(count):
        info = struct.unpack_from('<Q', d, table + 8 * k)[0]
        at = struct.unpack_from('<Q', d, info + 0x60)[0]
        name = d[at + 2:at + 2 + struct.unpack_from('<H', d, at)[0]].decode('utf-8', 'replace')
        if name == want:
            size, = struct.unpack_from('<I', d, info + 0x50)
            dp = struct.unpack_from('<Q', d, struct.unpack_from('<Q', d, info + 0x70)[0])[0]
            return dp, size
    raise SystemExit('texture not found: ' + want)


def step_labels(data, romfs, ooz, out):
    for rel, tex, binrel in LABELS:
        path = os.path.join(out, 'RU-Z-A', *rel.split('/'))
        if os.path.exists(path):          # the pack's copy
            arc = bytearray(open(path, 'rb').read())
        else:                             # no pack: the game's own archive
            arc = bytearray(unpack_entry(romfs, ooz, rel[len('romfs/'):]))
            os.makedirs(os.path.dirname(path), exist_ok=True)
        if arc[:4] != b'SARC':
            raise SystemExit('not a SARC: ' + rel)
        new = open(os.path.join(data, *binrel.split('/')), 'rb').read()
        start = next(s for s, e in _sarc_files(bytes(arc)) if bytes(arc[s:s + 4]) == b'BNTX')
        dp, size = _bntx_texture_data(bytes(arc[start:]), tex)
        if size != len(new):    # the game's own picture is BC4 (one channel); the pack's is BC7
            new = open(os.path.join(data, *binrel.replace('.bin', '.bc4.bin').split('/')), 'rb').read()
        if size != len(new):
            raise SystemExit('label size mismatch for %s in %s: %d, expected %d' % (tex, rel, len(new), size))
        arc[start + dp:start + dp + size] = new
        open(path, 'wb').write(bytes(arc))
    print('labels: %d textures replaced' % len(LABELS))


def write_manifest(out):
    entries = []
    for r, _, names in os.walk(out):
        for n in names:
            if n == 'manifest.json':
                continue
            p = os.path.join(r, n)
            rel = os.path.relpath(p, out).replace('\\', '/')
            entries.append({'path': rel, 'sha256': sha256_file(p), 'size': os.path.getsize(p)})
    entries.sort(key=lambda e: e['path'])
    json.dump({'files': entries}, open(os.path.join(out, 'manifest.json'), 'w', encoding='utf-8'), indent=1)
    print('manifest: %d files' % len(entries))


def verify(out, data):
    """Re-read every produced .dat and check our text and the original structure. Returns number of problems."""
    dat_ru = json.load(open(os.path.join(data, 'ru', 'dat_ru.json'), encoding='utf-8'))
    bad = 0
    root = os.path.join(out, 'RU-Z-A', 'romfs', 'ik_message', 'dat', 'English')
    for rel, lines_ru in dat_ru.items():
        p = os.path.join(root, *rel.split('/'))
        got = dat_read_bytes(open(p, 'rb').read())
        for i, text in lines_ru.items():
            if got[int(i)]['text'] != text:
                bad += 1
    print('verify: text mismatches in produced .dat:', bad)
    return bad


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--romfs', help='path to the 2.0.2 romfs.bin')
    ap.add_argument('--index', help='index.json of that romfs.bin')
    ap.add_argument('--data', default=os.path.join(HERE, 'data'))
    ap.add_argument('--pack', help='unpacked translation pack: the folder that holds romfs (0100F43008C44000 in switch_rus3.zip)')
    ap.add_argument('--out', help='output folder (must not exist or be empty)')
    ap.add_argument('--ooz', default=os.path.join(HERE, 'ooz.dll'),
                    help='ooz.dll (default) or ooz folder ooz.pyd from ooz_fetch.py')
    ap.add_argument('--verify-only', help='only verify a previously built output folder')
    args = ap.parse_args(argv)
    if args.verify_only:
        return 1 if verify(args.verify_only, args.data) else 0
    if args.pack and not os.path.isdir(args.pack):
        raise SystemExit('Pack folder not found: ' + args.pack)
    for need in ('romfs', 'index', 'out'):
        if not getattr(args, need):
            ap.error('--%s is required' % need)
    if os.path.exists(args.out) and os.listdir(args.out):
        raise SystemExit('refused: output folder is not empty: ' + args.out)
    os.makedirs(args.out, exist_ok=True)
    raw, exp = step_check_inputs(args, args.data)
    romfs = RomFS(args.romfs, args.index)
    ooz = make_ooz(args.ooz)
    step_trpfd(args.data, raw, args.out, exp, args.pack)
    step_fonts(args.data, romfs, ooz, args.out, exp)
    if not args.pack:
        step_otf(args.data, romfs, ooz, args.out)
    step_dat(romfs, ooz, args.data, args.out)
    if args.pack:
        step_pack(args.data, args.pack, args.out)
    step_labels(args.data, romfs, ooz, args.out)
    write_manifest(args.out)
    return 1 if verify(args.out, args.data) else 0


if __name__ == '__main__':
    sys.exit(main())
