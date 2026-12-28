"""Builds the eight Russian font_din_* files of the mod on the player's PC.

The repository holds only a *skeleton* per font (data/fonts-skel): the container, the grid and metrics of the game's
own font, the CMAP table, and the widths and pixels of the Cyrillic glyphs and numero sign (drawn from Roboto Condensed, Apache License
2.0, by this project). Every other glyph is blank in the skeleton.
build() takes the player's original font from the game's RomFS and copies those glyphs into the skeleton at their own
size: the game draws the glyphs of a composite font (level label, HP) at their pixel size, so a scaled copy shows
bigger or smaller than the original. The game's font is never shipped.

Layout of a sheet: a BNTX texture, BC4, block-linear, one or two layers. TGLP gives the cell size and the grid; cells
are one pixel apart, each glyph upside down, rows counted from the bottom of the layer. CMAP maps code points to glyph
indices, CWDH holds (left, glyph width, char width) per index.

needs Pillow
"""
import struct

from PIL import Image

BLOCK_ROWS = 16        # 16 GOBs per block


# ---- block-linear layout (Tegra X1)
def _gob(xb, y, wg, bh):
    return ((y // (8 * bh)) * 512 * bh * wg + (xb // 64) * 512 * bh + ((y % (8 * bh)) // 8) * 512
            + ((xb % 64) // 32) * 256 + ((y % 8) // 2) * 64 + ((xb % 32) // 16) * 32 + (y % 2) * 16 + (xb % 16))


def deswizzle(data, w, h, bpe, bh):
    wg = (w * bpe + 63) // 64
    out = bytearray(w * h * bpe)
    for y in range(h):
        for x in range(w):
            s = _gob(x * bpe, y, wg, bh)
            out[(y * w + x) * bpe:(y * w + x + 1) * bpe] = data[s:s + bpe]
    return bytes(out)


def swizzle(lin, w, h, bpe, bh, out):
    wg = (w * bpe + 63) // 64
    for y in range(h):
        for x in range(w):
            s = _gob(x * bpe, y, wg, bh)
            out[s:s + bpe] = lin[(y * w + x) * bpe:(y * w + x + 1) * bpe]


# ---- BC4
def bc4_decode(b):
    a0, a1 = b[0], b[1]
    idx = int.from_bytes(b[2:8], 'little')
    if a0 > a1:
        pal = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
    else:
        pal = [a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255]
    return [pal[(idx >> (3 * i)) & 7] for i in range(16)]


def bc4_encode_block(v):
    a0, a1 = max(v), min(v)
    if a0 == a1:
        return bytes([a0, a1]) + bytes(6)
    pal = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
    idx = 0
    for k, x in enumerate(v):
        best = min(range(8), key=lambda q: abs(pal[q] - x))
        idx |= best << (3 * k)
    return bytes([a0, a1]) + idx.to_bytes(6, 'little')


def parse_tex(full):
    base = full.find(b'BNTX')
    if base < 0:
        raise ValueError('no BNTX in the font')
    d = full[base:]
    count, table = struct.unpack_from('<IQ', d, 0x24)
    info = struct.unpack_from('<Q', d, table)[0]
    fmt, = struct.unpack_from('<I', d, info + 0x1c)
    w, h = struct.unpack_from('<II', d, info + 0x24)
    size, = struct.unpack_from('<I', d, info + 0x50)
    dp = struct.unpack_from('<Q', d, struct.unpack_from('<Q', d, info + 0x70)[0])[0]
    if fmt != 0x1d01:
        raise ValueError('font texture is not BC4: %x' % fmt)
    layers = size // ((w // 4) * (h // 4) * 8)
    return dict(w=w, h=h, layers=layers, data=base + dp, size=size)


def decode_layers(full, t):
    imgs = []
    per = t['size'] // t['layers']
    bw, bh = t['w'] // 4, t['h'] // 4
    for k in range(t['layers']):
        raw = full[t['data'] + k * per: t['data'] + (k + 1) * per]
        lin = deswizzle(raw, bw, bh, 8, BLOCK_ROWS)
        img = Image.new('L', (t['w'], t['h']))
        px = img.load()
        for by in range(bh):
            for bx in range(bw):
                v = bc4_decode(lin[(by * bw + bx) * 8:(by * bw + bx) * 8 + 8])
                for j in range(4):
                    for i in range(4):
                        px[bx * 4 + i, by * 4 + j] = v[j * 4 + i]
        imgs.append(img)
    return imgs


def encode_layer(img, w, h):
    bw, bh = w // 4, h // 4
    px = img.load()
    lin = bytearray(bw * bh * 8)
    for by in range(bh):
        for bx in range(bw):
            v = [px[bx * 4 + i, by * 4 + j] for j in range(4) for i in range(4)]
            lin[(by * bw + bx) * 8:(by * bw + bx) * 8 + 8] = bc4_encode_block(v)
    out = bytearray(len(lin))
    swizzle(bytes(lin), bw, bh, 8, BLOCK_ROWS, out)
    return bytes(out)


class Grid:
    """Where glyph index i sits in a sheet, from TGLP."""

    def __init__(self, d, tex):
        tg = d.find(b'TGLP')
        self.w, self.h = d[tg + 8], d[tg + 9]
        self.base = struct.unpack_from('<H', d, tg + 16)[0]
        self.cols, self.rows = struct.unpack_from('<HH', d, tg + 20)
        self.sheet_h = tex['h']

    def box(self, i):
        layer, local = divmod(i, self.cols * self.rows)
        r, c = divmod(local, self.cols)
        x, y = c * (self.w + 1), self.sheet_h - (self.h + 1) * (r + 1)
        return layer, (x, y, x + self.w, y + self.h)

    def cell(self, layers, i):
        layer, box = self.box(i)
        return layers[layer].crop(box).transpose(Image.FLIP_TOP_BOTTOM)


# ---- FINF / CMAP / CWDH
def _finf(d):
    fin = d.find(b'FINF')
    if fin < 0:
        raise ValueError('no FINF in the font')
    return fin


def read_cmap(d):
    """code point -> glyph index over the three CMAP types: 0 direct, 1 table, 2 scan."""
    fin = _finf(d)
    _, _, cmap = struct.unpack_from('<III', d, fin + 20)
    off = cmap - 8
    m = {}
    while off > 0:
        beg, end, meth, nxt = struct.unpack_from('<IIII', d, off + 8)
        if meth == 0:
            first = struct.unpack_from('<H', d, off + 24)[0]
            for k in range(end - beg + 1):
                m[beg + k] = first + k
        elif meth == 1:
            for k in range(end - beg + 1):
                v = struct.unpack_from('<H', d, off + 24 + 2 * k)[0]
                if v != 0xFFFF:
                    m[beg + k] = v
        elif meth == 2:
            cnt = struct.unpack_from('<H', d, off + 24)[0]
            for k in range(cnt):
                c, v = struct.unpack_from('<II', d, off + 28 + 8 * k)
                m[c] = v
        off = nxt - 8 if nxt else 0
    return m


def cwdh_pos(d):
    """glyph index -> file offset of its 3-byte CWDH entry."""
    fin = _finf(d)
    _, cwdh, _ = struct.unpack_from('<III', d, fin + 20)
    off = cwdh - 8
    pos = {}
    while off > 0:
        first, last = struct.unpack_from('<HH', d, off + 8)
        nxt = struct.unpack_from('<I', d, off + 12)[0]
        for i in range(first, last + 1):
            pos[i] = off + 16 + 3 * (i - first)
        off = nxt - 8 if nxt else 0
    return pos


def transplant_codes(skeleton, original):
    """Code points that both files map: the glyphs the game's own font supplies."""
    return sorted(set(read_cmap(skeleton)) & set(read_cmap(original)))


def build(skeleton, original):
    """skeleton, original: bytes of the two BFFNT files. Returns the finished font and the number of glyphs copied."""
    o, m = original, skeleton
    full = bytearray(m)
    ot, t = parse_tex(o), parse_tex(m)
    og, mg = Grid(o, ot), Grid(m, t)
    olayers, layers = decode_layers(o, ot), decode_layers(m, t)
    ocmap, ocw_pos = read_cmap(o), cwdh_pos(o)
    mcmap, mcw_pos = read_cmap(m), cwdh_pos(m)

    # Skeletons with the original's cell size take its cells as they are. The three fonts of the composite labels keep
    # a larger cell. There a glyph is turned over within the whole grid step (one pixel more than the cell) and the baseline of the
    # original (bottom of the capital H) goes on the skeleton's baseline.
    dy, tw, th = 0, mg.w, mg.h
    if (og.w, og.h) != (mg.w, mg.h):
        tw, th = mg.w + 1, mg.h + 1
        dy = mg.base - og.cell(olayers, ocmap[ord('H')]).point(lambda p: 255 if p > 80 else 0).getbbox()[3]

    done, touched = 0, set()
    for code in transplant_codes(m, o):
        oi, mi = ocmap[code], mcmap[code]
        if oi not in ocw_pos or mi not in mcw_pos:
            continue
        cell = og.cell(olayers, oi)
        if cell.getbbox():
            tgt = Image.new('L', (tw, th), 0)
            tgt.paste(cell.crop((0, 0, mg.w, og.h)), (0, dy))
            layer, box = mg.box(mi)
            layers[layer].paste(tgt.transpose(Image.FLIP_TOP_BOTTOM), box[:2])
            touched.add(layer)
        left, width, advance = struct.unpack_from('<bBb', o, ocw_pos[oi])
        struct.pack_into('<bBb', full, mcw_pos[mi], left, min(width, mg.w), advance)   # one sign is wider than the cell
        done += 1

    per = t['size'] // t['layers']
    for n in sorted(touched):
        full[t['data'] + n * per: t['data'] + (n + 1) * per] = encode_layer(layers[n], t['w'], t['h'])
    return bytes(full), done
