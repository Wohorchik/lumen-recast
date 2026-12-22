"""Check tools/make_za_icons.py without game data: every style names every role the icon list uses, the Xbox and
PlayStation face letters follow the layout rule (by label vs by position), and `make` writes a valid ZAICONS1 table for
each style from a synthetic survey of blank BC4/BC5 images."""
import json
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'tools'))
import make_za_icons as zi  # noqa: E402

roles = {r for roles, _ in zi.ICONS.values() for r in roles.split('+')}
arrow_roles = {r for roles, sil in zi.ICONS.values() if sil in ('dpad', 'pair') for r in roles.split('+')}
for style, keys in zi.STYLES.items():
    # styles that keep the game's d-pad arrows draw no arrow role
    missing = roles - set(keys) - (arrow_roles if style in zi.KEEP_ARROWS else set())
    assert not missing, (style, missing)
assert set(zi.STYLES) == {'pc', 'ps', 'ps-label', 'xbox', 'xbox-label'}
x, xl = zi.STYLES['xbox'], zi.STYLES['xbox-label']
assert [xl[r][1] for r in 'A B X Y'.split()] == ['A', 'B', 'X', 'Y']
assert [x[r][1] for r in 'A B X Y'.split()] == ['B', 'A', 'Y', 'X']
assert xl['ZL'] == ('text', 'LT') and xl['R'] == ('text', 'RB') and xl['PLUS'] == ('sym', 'options')
assert zi.STYLES['ps-label']['A'] == ('sym', 'cross') and zi.STYLES['ps']['A'] == ('sym', 'circle')

# A survey entry per icon: 32x32 BC5 (fmt 0x1e01, 16 bytes a block), one GOB per block (lay 0): 2 GOBs wide = 1024 bytes
survey = {}
for i, name in enumerate(sorted(zi.ICONS)):
    survey[name] = {'w': 32, 'h': 32, 'fmt': 0x1e01, 'lay': 0, 'size': 1024, 'hash': 0x1000 + i, 'raw': (b'\0' * 1024).hex()}
with tempfile.TemporaryDirectory() as tmp:
    sj = Path(tmp) / 'survey.json'
    sj.write_text(json.dumps(survey))
    for style in zi.STYLES:
        out = Path(tmp) / f'ui-icons-{style}.bin'
        zi.make(str(sj), style, str(out))
        b = out.read_bytes()
        assert b[:8] == b'ZAICONS1', style
        n = struct.unpack_from('<I', b, 8)[0]
        kept = len(zi.ICONS) - (0 if style == 'pc' else
                                sum(1 for _, sil in zi.ICONS.values() if sil in ('dpad', 'pair')))
        assert n == kept, (style, n, kept)
        pos, hashes = 16, set()
        for _ in range(n):
            h, fmt, w, hh, size = struct.unpack_from('<QIIII', b, pos)
            assert fmt == 0x4B and (w, hh, size) == (32, 32, 1024), style
            hashes.add(h)
            pos += 24 + size + (-size % 8)
        assert pos == len(b) and len(hashes) == n, style
print(f'za icons styles: {len(zi.STYLES)} styles, {len(zi.ICONS)} icons passed')
