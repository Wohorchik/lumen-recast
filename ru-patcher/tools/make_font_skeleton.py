"""Developer tool: makes data/fonts-skel from the finished fonts in data/fonts.

A skeleton is a finished font with every glyph blanked except the Cyrillic ones that this project drew (Cyrillic
letters and the numero sign). ru_font.build() fills the blanks from the player's own game font.

Glyphs the game's own font has for code points that the finished font lacks (en dash, curly quotes, accented
letters, ...) get new glyph slots: blank cells after the last glyph, a CWDH entry and a CMAP scan entry each. The
slots are named by code point only; ru_font.build() draws the game's glyph into them.

usage: python make_font_skeleton.py <fonts dir> <skeleton out dir> <dir of the game's originals, orig-<name> files>
"""
import os
import struct
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import ru_font as F  # noqa: E402
from PIL import Image  # noqa: E402

OWN = set(range(0x410, 0x450)) | {0x401, 0x451, 0x2116}


def add_slots(d, codes):
    """d: BFFNT bytes; codes: code points to add. Returns the grown file."""
    d = bytearray(d)
    fin = d.find(b'FINF')
    tglp, cwdh, cmap = struct.unpack_from('<III', d, fin + 20)
    cw_blk = cwdh - 8
    first, last = struct.unpack_from('<HH', d, cw_blk + 8)
    if struct.unpack_from('<I', d, cw_blk + 12)[0]:
        raise SystemExit('CWDH has more than one block')
    n_old = last - first + 1
    new_idx = {}
    for k, c in enumerate(sorted(codes)):
        new_idx[c] = last + 1 + k
    n_new = n_old + len(new_idx)
    if last + len(new_idx) >= 2 * F.PER_LAYER:
        raise SystemExit('no room for %d glyph slots' % len(new_idx))
    old_size = struct.unpack_from('<I', d, cw_blk + 4)[0]
    size = 16 + n_new * 3
    size += (-size) % 4
    grow = size - old_size
    body = bytes(d[cw_blk + 16: cw_blk + 16 + n_old * 3]) + bytes(3 * len(new_idx))
    body += bytes(size - 16 - len(body))
    d[cw_blk: cw_blk + old_size] = bytes(d[cw_blk: cw_blk + 16]) + body
    struct.pack_into('<I', d, cw_blk + 4, size)
    struct.pack_into('<H', d, cw_blk + 10, last + len(new_idx))
    # CMAP moved by grow
    struct.pack_into('<I', d, fin + 28, cmap + grow)
    off = cmap + grow - 8
    scan_blk = None
    while True:
        beg, end, meth, nxt = struct.unpack_from('<IIII', d, off + 8)
        if nxt:
            struct.pack_into('<I', d, off + 20, nxt + grow)
            nxt += grow
        if meth == 2:
            scan_blk = off
        if not nxt:
            break
        off = nxt - 8
    if scan_blk is None:
        raise SystemExit('no CMAP scan block')
    cnt = struct.unpack_from('<H', d, scan_blk + 24)[0]
    pairs = [struct.unpack_from('<II', d, scan_blk + 28 + 8 * k) for k in range(cnt)]
    pairs += sorted(new_idx.items())
    pairs.sort()
    blk_size = struct.unpack_from('<I', d, scan_blk + 4)[0]
    tail = bytes(d[scan_blk + 28 + 8 * cnt: scan_blk + blk_size])
    blk = bytearray(bytes(d[scan_blk: scan_blk + 28]) + b''.join(struct.pack('<II', c, v) for c, v in pairs) + tail)
    struct.pack_into('<H', blk, 24, len(pairs))
    struct.pack_into('<I', blk, 4, len(blk))
    d[scan_blk: scan_blk + blk_size] = blk
    struct.pack_into('<I', d, 0x0C, len(d))
    return bytes(d)


def main():
    src, dst, origs = sys.argv[1:4]
    os.makedirs(dst, exist_ok=True)
    for name in sorted(os.listdir(src)):
        if not name.endswith('.bffnt'):
            continue
        d = open(os.path.join(src, name), 'rb').read()
        full = bytearray(d)
        t = F.parse_tex(d)
        up = [F.flip_cells(l) for l in F.decode_layers(d, t)]
        cm = F.read_cmap(d)
        blank = Image.new('L', (F.CELL_W, F.CELL_H), 0)
        n = 0
        for code, idx in cm.items():
            if code in OWN:
                continue
            layer, x0, y0 = F.cell_origin(idx)
            up[layer].paste(blank, (x0, y0))
            n += 1
        per = t['size'] // t['layers']
        for k in range(t['layers']):
            full[t['data'] + k * per:t['data'] + (k + 1) * per] = F.encode_layer(F.flip_cells(up[k]), t['w'], t['h'])
        orig = open(os.path.join(origs, 'orig-' + name), 'rb').read()
        extra = sorted(set(F.read_cmap(orig)) - set(cm))
        out = add_slots(bytes(full), extra)
        open(os.path.join(dst, name), 'wb').write(out)
        print(name, 'blanked', n, 'of', len(cm), '; new slots', len(extra))


if __name__ == '__main__':
    main()
