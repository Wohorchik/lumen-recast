"""tools/make_za_icons.py without game files: a made-up survey (random bytes in the shape of the game's icon_key_* BC4
and BC5 textures) through every style, the table format runtime/ui_icons.c reads, the Xbox letters by position and by
label, and `all` (make_all) leaving no survey or temporary file behind.

    python tests/make_za_icons_test.py
"""
import json
import os
import random
import struct
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import make_za_icons as m  # noqa: E402


def fake_survey(path):
    rnd = random.Random(7)
    out = {}
    for i, name in enumerate(sorted(m.ICONS)):
        w, h = (32, 40) if i % 5 == 0 else (32, 32)
        if name in m.BAKED:   # the menu tags are 102 pixels wide
            w, h = 102, 42 if name.endswith('_00^t') else 36
        fmt = 0x1e01 if i % 2 or name in m.BAKED else 0x1d01
        bpe = 16 if fmt == 0x1e01 else 8
        wg = ((w + 3) // 4 * bpe + 63) // 64
        size = (((h + 3) // 4 + 7) // 8) * 512 * wg
        raw = bytes(rnd.randrange(256) for _ in range(size))
        out[name] = dict(fmt=fmt, w=w, h=h, lay=0, size=size, mips=1, hash=m.fnv64(raw), raw=raw.hex())
    Path(path).write_text(json.dumps(out))
    return out


def read_table(path):
    b = Path(path).read_bytes()
    assert b[:8] == b'ZAICONS1', path
    n, = struct.unpack_from('<I', b, 8)
    pos, entries = 16, []
    for _ in range(n):
        h, fmt, w, hh, size = struct.unpack_from('<QIIII', b, pos)
        pos += 24
        assert fmt in (0x49, 0x4B) and size <= 8192, (fmt, size)
        entries.append((h, fmt, w, hh, size))
        pos += (size + 7) & ~7
    assert pos == len(b), (pos, len(b))
    return entries


def main():
    # the letters: by label each Switch letter stays, by position (pad_layout = nintendo) A/B and X/Y swap
    lab, pos = m.STYLES['xbox-label'], m.STYLES['xbox']
    assert [lab[r][1] for r in 'A B X Y'.split()] == ['A', 'B', 'X', 'Y']
    assert [pos[r][1] for r in 'A B X Y'.split()] == ['B', 'A', 'Y', 'X']
    assert [lab[r][1] for r in ('L', 'R', 'ZL', 'ZR')] == ['LB', 'RB', 'LT', 'RT']
    assert lab['PLUS'] == ('sym', 'options') and lab['MINUS'] == ('sym', 'view')
    with tempfile.TemporaryDirectory() as d:
        survey = os.path.join(d, 'survey.json')
        icons = fake_survey(survey)
        for style in m.STYLES:
            out = os.path.join(d, f'ui-icons-{style}.bin')
            m.make(survey, style, out)
            entries = read_table(out)
            want = len(m.ICONS) if style == 'pc' else sum(1 for v in m.ICONS.values() if v[1] not in ('dpad', 'pair'))
            assert len(entries) == want, (style, len(entries), want)
            hashes = {e['hash'] for e in icons.values()}
            assert all(h in hashes for h, *_ in entries), style
        # all: the survey step is replaced (it needs the game and ooz); every table written, nothing else left
        real = m.survey
        m.survey = lambda romfs_bin, index_json, out_json, ooz_path=None: Path(out_json).write_text(Path(survey).read_text())
        try:
            dest = os.path.join(d, 'game')
            done = m.make_all('romfs.bin', 'index.json', dest)
        finally:
            m.survey = real
        assert sorted(os.listdir(dest)) == sorted(f'ui-icons-{s}.bin' for s in done), os.listdir(dest)
        assert set(done) == set(m.STYLES)
    print(f'make_za_icons: {len(m.STYLES)} styles checked')


if __name__ == '__main__':
    main()
