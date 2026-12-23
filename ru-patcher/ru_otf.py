"""Adds Cyrillic letters to the game's own UniversNextPro-Cond / -BoldCond .bfotf menu fonts.

The game's UniversNext has no Cyrillic, so the menus fall back to a wide CJK face and Russian looks letter-spaced. The
letters added here come from Roboto Condensed (Apache License 2.0, see data/cyr/LICENSE-Roboto-Condensed.txt) and are merged into
the player's own font at patch time; the result is written only to the player's mod folder.

bfotf container: 4 bytes magic 0x18029a7f, 4 bytes big-endian size of the body, then an OpenType font. The whole file is
XOR-ed word by word (little-endian 32-bit) with a key that is stored nowhere; it is magic ^ first encoded word.
"""
import io
import os
import struct

BFOTF_MAGIC = 0x18029A7F
DATA_KEY_XOR = 0x06186249       # the key every game font uses, only a default for encode()


def decode_bfotf(raw):
    """-> (sfnt bytes, key)"""
    if len(raw) < 16:
        raise ValueError('not a bfotf container')
    key = struct.unpack_from('<I', raw, 0)[0] ^ BFOTF_MAGIC
    n = len(raw) // 4
    words = struct.unpack('<%dI' % n, raw[:n * 4])
    dec = struct.pack('<%dI' % n, *[w ^ key for w in words]) + raw[n * 4:]
    size = struct.unpack_from('>I', dec, 4)[0]
    if dec[8:12] not in (b'OTTO', b'\x00\x01\x00\x00') or size > len(dec) - 8:
        raise ValueError('not a bfotf container')
    return dec[8:8 + size], key


def encode_bfotf(sfnt, key):
    body = sfnt + b'\0' * ((-len(sfnt)) % 4)
    dec = struct.pack('<I', BFOTF_MAGIC) + struct.pack('>I', len(body)) + body
    n = len(dec) // 4
    words = struct.unpack('<%dI' % n, dec)
    return struct.pack('<%dI' % n, *[w ^ key for w in words])


def merge_cyrillic(sfnt, cyr_ttf_path):
    """Returns the sfnt of the original CFF font plus the Cyrillic glyphs of the TrueType font at cyr_ttf_path."""
    from fontTools.pens.t2CharStringPen import T2CharStringPen
    from fontTools.pens.transformPen import TransformPen
    from fontTools.ttLib import TTFont

    font = TTFont(io.BytesIO(sfnt))
    src = TTFont(cyr_ttf_path)
    if 'CFF ' not in font:
        raise ValueError('only CFF-based fonts are supported')
    cff = font['CFF '].cff
    top = cff.topDictIndex[0]
    if hasattr(top, 'FDArray'):
        raise ValueError('CID-keyed CFF is not supported')
    cs = top.CharStrings
    private = top.Private
    scale = font['head'].unitsPerEm / float(src['head'].unitsPerEm)

    src_cmap = src.getBestCmap()
    src_glyphs = src.getGlyphSet()
    src_hmtx = src['hmtx']
    cmaps = [t for t in font['cmap'].tables if t.isUnicode()]
    have = set(font.getBestCmap())
    order = list(font.getGlyphOrder())
    added = 0
    for code in sorted(src_cmap):
        if code in have:
            continue
        sname = src_cmap[code]
        name = 'uni%04X' % code
        adv = int(round(src_hmtx[sname][0] * scale))
        lsb = int(round(src_hmtx[sname][1] * scale))
        # fontTools writes the width into the charstring as given, but a CFF charstring stores it relative to
        # nominalWidthX (and leaves it out when it equals defaultWidthX). The game reads the advance from here.
        rel = None if adv == private.defaultWidthX else adv - private.nominalWidthX
        pen = T2CharStringPen(rel, src_glyphs)
        src_glyphs[sname].draw(TransformPen(pen, (scale, 0, 0, scale, 0, 0)))
        cstr = pen.getCharString(private=private, globalSubrs=cff.GlobalSubrs)
        cs.charStringsIndex.append(cstr)
        cs.charStrings[name] = len(cs.charStringsIndex) - 1
        order.append(name)
        font['hmtx'].metrics[name] = (adv, lsb)
        for t in cmaps:
            if code <= 0xFFFF or t.format in (12, 13):
                t.cmap[code] = name
        added += 1
    added += _add_signs(font, cs, cmaps, order)
    top.charset = list(order)
    font.setGlyphOrder(order)
    cff.topDictIndex[0].charset = list(order)
    # Declare the new range: the engine may take the "covered scripts" from OS/2, as the Cyrillic fonts of the pack do.
    os2 = font['OS/2']
    os2.ulUnicodeRange1 |= 1 << 9          # Cyrillic
    if hasattr(os2, 'ulCodePageRange1'):
        os2.ulCodePageRange1 |= 1 << 2     # code page 1251
    for tag in ('DSIG',):
        if tag in font:
            del font[tag]
    out = io.BytesIO()
    font.save(out)
    return out.getvalue(), added


def _add_signs(font, cs, cmaps, order):
    """The two signs of the Russian text that neither the game's font nor the Cyrillic subset has: the stress mark
    (U+0301, the font's own acute made zero-width and moved over the previous letter) and the arrow (drawn here to the
    size of the font's own hyphen and capital H)."""
    from fontTools.pens.boundsPen import BoundsPen
    from fontTools.pens.t2CharStringPen import T2CharStringPen
    from fontTools.pens.transformPen import TransformPen

    private, subrs = font['CFF '].cff.topDictIndex[0].Private, font['CFF '].cff.GlobalSubrs
    have = dict(font.getBestCmap())
    glyphs = font.getGlyphSet()

    def bounds(code):
        pen = BoundsPen(glyphs)
        glyphs[have[code]].draw(pen)
        return pen.bounds

    def add(code, adv, draw):
        name = 'uni%04X' % code
        pen = T2CharStringPen(None if adv == private.defaultWidthX else adv - private.nominalWidthX, glyphs)
        draw(pen)
        cs.charStringsIndex.append(pen.getCharString(private=private, globalSubrs=subrs))
        cs.charStrings[name] = len(cs.charStringsIndex) - 1
        order.append(name)
        box = BoundsPen(None)
        draw(box)
        font['hmtx'].metrics[name] = (adv, int(round(box.bounds[0])))
        for t in cmaps:
            t.cmap[code] = name

    added = 0
    if 0x301 not in have and 0xB4 in have:
        x0, _, x1, _ = bounds(0xB4)
        dx = -round(0.24 * font['head'].unitsPerEm + (x0 + x1) / 2)
        add(0x301, 0, lambda pen: glyphs[have[0xB4]].draw(TransformPen(pen, (1, 0, 0, 1, dx, 0))))
        added += 1
    if 0x2192 not in have:
        _, hy0, _, hy1 = bounds(ord('-'))
        cap = bounds(ord('H'))[3]
        t, mid = hy1 - hy0, cap / 2
        side, length = round(cap * 0.1), round(cap * 0.95)
        head, half = round(cap * 0.34), round(cap * 0.3)
        tip = side + length
        points = [(side, mid - t / 2), (tip - head, mid - t / 2), (tip - head, mid - half), (tip, mid),
                  (tip - head, mid + half), (tip - head, mid + t / 2), (side, mid + t / 2)]

        def arrow(pen):
            pen.moveTo((round(points[0][0]), round(points[0][1])))
            for x, y in points[1:]:
                pen.lineTo((round(x), round(y)))
            pen.closePath()
        add(0x2192, length + 2 * side, arrow)
        added += 1
    return added

def build_bfotf(orig_raw, cyr_ttf_path):
    sfnt, key = decode_bfotf(orig_raw)
    merged, added = merge_cyrillic(sfnt, cyr_ttf_path)
    return encode_bfotf(merged, key), added
