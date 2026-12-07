"""Builds the seven Russian font_din_* files of the mod on the player's PC.

The repository holds only a *skeleton* per font (data/fonts-skel): the container, the CMAP/CWDH tables and the
Cyrillic glyphs (drawn from Roboto Condensed, Apache License 2.0, by this project). Every glyph that the game's own font
has (Latin, digits, punctuation) is blank in the skeleton. build() takes the player's original font from the game's
RomFS and draws those glyphs into the skeleton, scaled to the skeleton's cell size. The game's font is never shipped.

Layout of the sheet: one BNTX texture, BC4, two 1024x1024 layers, block-linear. Glyphs sit in 40x48 cells, 25 per row
and 21 rows per layer, each cell upside down; index rows count up from the bottom of the layer. CMAP maps code points
to glyph indices, CWDH holds (left, glyph width, char width) per index.

needs Pillow (resize with Lanczos)
"""
import struct

from PIL import Image

CELL_W, CELL_H, COLS, ROWS = 40, 48, 25, 21
GRID_Y0 = 16
PER_LAYER = COLS * ROWS
BLOCK_ROWS = 16        # 16 GOBs per block
MOD_FINF_W = 51        # FINF width of every skeleton
MOD_BASE = 39          # bottom row of the capital H ink in the skeleton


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


def cell_origin(i):
    layer, local = divmod(i, PER_LAYER)
    r, c = divmod(local, COLS)
    return layer, c * CELL_W, GRID_Y0 + (ROWS - 1 - r) * CELL_H


def flip_cells(img):
    """Flips every 40x48 cell upside down (the sheet stores each glyph inverted)."""
    out = img.copy()
    for r in range(ROWS):
        for c in range(COLS):
            y0 = GRID_Y0 + r * CELL_H
            box = (c * CELL_W, y0, c * CELL_W + CELL_W, y0 + CELL_H)
            out.paste(img.crop(box).transpose(Image.FLIP_TOP_BOTTOM), box[:2])
    return out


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
    """skeleton, original: bytes of the two BFFNT files. Returns the finished font and the number of glyphs drawn."""
    o, m = original, skeleton
    full = bytearray(m)

    # the original sheet: one layer, cells of its own size, rows from the bottom, cells upside down
    ot = parse_tex(o)
    oimg = decode_layers(o, ot)[0]
    tg = o.find(b'TGLP')
    ocw, och = o[tg + 8], o[tg + 9]
    ocols, orows = struct.unpack_from('<HH', o, tg + 20)
    of = _finf(o)
    o_w = o[of + 10]
    ocmap, ocw_pos = read_cmap(o), cwdh_pos(o)

    k = float(MOD_FINF_W) / o_w
    # baseline = bottom of the capital H ink in the original
    hi = ocmap[ord('H')]
    hr, hc = divmod(hi, ocols)
    hx, hy = hc * (ocw + 1), ot['h'] - (och + 1) * (hr + 1)
    o_base = oimg.crop((hx, hy, hx + ocw, hy + och)).transpose(Image.FLIP_TOP_BOTTOM).point(
        lambda p: 255 if p > 80 else 0).getbbox()[3]

    t = parse_tex(m)
    up = [flip_cells(l) for l in decode_layers(m, t)]
    mcmap, mcw_pos = read_cmap(m), cwdh_pos(m)

    done = 0
    for code in transplant_codes(m, o):
        oi, mi = ocmap[code], mcmap[code]
        if oi not in ocw_pos or mi not in mcw_pos:
            continue
        r, c = divmod(oi, ocols)
        x0, y0 = c * (ocw + 1), ot['h'] - (och + 1) * (r + 1)
        cell = oimg.crop((x0, y0, x0 + ocw, y0 + och)).transpose(Image.FLIP_TOP_BOTTOM)
        if not cell.getbbox():
            continue
        nw, nh = max(1, round(ocw * k)), max(1, round(och * k))
        cell = cell.resize((nw, nh), Image.LANCZOS)
        dy = MOD_BASE - round(o_base * k)
        layer, mx, my = cell_origin(mi)
        tgt = Image.new('L', (CELL_W, CELL_H), 0)
        src_top = max(0, -dy)
        tgt.paste(cell.crop((0, src_top, min(nw, CELL_W), min(nh, CELL_H - dy + src_top))), (0, max(0, dy)))
        up[layer].paste(tgt, (mx, my))
        ol, og, oc = struct.unpack_from('<bBb', o, ocw_pos[oi])
        struct.pack_into('<bBb', full, mcw_pos[mi], round(ol * k), min(255, round(og * k)), min(127, round(oc * k)))
        done += 1

    per = t['size'] // t['layers']
    for kk in range(t['layers']):
        full[t['data'] + kk * per: t['data'] + (kk + 1) * per] = encode_layer(flip_cells(up[kk]), t['w'], t['h'])
    return bytes(full), done
