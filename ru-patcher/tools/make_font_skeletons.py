"""Developer tool: makes data/fonts-skel from finished fonts.

A skeleton keeps only the glyphs this project drew (Cyrillic, the numero sign, and the note and arrow drawn here). Everything else is written from
scratch as blank: the sheets start empty and only the cells of our glyphs are copied over, and every other width entry
is zero. So no pixel of the game's fonts, of another font pack, or of an unused glyph slot can stay behind.
ru_font.build() copies the game's own glyphs back from the player's RomFS.

usage: python make_font_skeletons.py <finished fonts dir> <original game fonts dir> <out dir>
"""
import os
import struct
import sys

from PIL import Image, ImageDraw

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import ru_font as f  # noqa: E402


# Signs of the Russian text that the game's fonts do not have. They go into the three fonts with a larger cell, which
# have a blank glyph of their own for each; in the other fonts these codes share one replacement glyph.
NOTE, ARROW = 0x266A, 0x2192


def draw_sign(code, w, h, base, cap, stem):
    """An upright cell of w x h with the sign standing on row `base`, and its (left, width, advance)."""
    k = 4
    im = Image.new('L', (w * k, h * k), 0)
    d = ImageDraw.Draw(im)
    b, c, s = base * k, cap * k, max(2.0, stem) * k
    if code == ARROW:
        x0, x1, mid, head, half = k, k + c * 0.95, b - c / 2, c * 0.36, c * 0.3
        d.rectangle((x0, mid - s / 2, x1 - head, mid + s / 2), fill=255)
        d.polygon([(x1 - head, mid - half), (x1, mid), (x1 - head, mid + half)], fill=255)
    else:
        rx, ry = c * 0.21, c * 0.15
        d.ellipse((k, b - 2 * ry, k + 2 * rx, b), fill=255)
        sx, top = k + 2 * rx - s * 0.8, b - c
        d.rectangle((sx, top, sx + s * 0.8, b - ry), fill=255)
        d.polygon([(sx, top), (sx + s * 0.8, top), (sx + c * 0.36, top + c * 0.24), (sx + c * 0.38, top + c * 0.46),
                   (sx + c * 0.26, top + c * 0.3), (sx + s * 0.8, top + c * 0.24), (sx, top + c * 0.2)], fill=255)
    out = im.resize((w, h), Image.LANCZOS)
    right = out.point(lambda p: 255 if p > 40 else 0).getbbox()[2]
    return out, (0, right, right + 1)


def stem_of(cell):
    """Width in pixels of the left stroke of a capital H, a quarter of the way up."""
    bb = cell.point(lambda p: 255 if p > 127 else 0).getbbox()
    y, x, total = bb[3] - (bb[3] - bb[1]) // 4, bb[0], 0
    while x < cell.width and cell.getpixel((x, y)) < 40:
        x += 1
    while x < cell.width and cell.getpixel((x, y)) >= 40:
        total += cell.getpixel((x, y))
        x += 1
    return total / 255


def main(done_dir, orig_dir, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    for name in sorted(n for n in os.listdir(done_dir) if n.endswith('.bffnt')):
        d = bytearray(open(os.path.join(done_dir, name), 'rb').read())
        orig = open(os.path.join(orig_dir, name), 'rb').read()
        t = f.parse_tex(bytes(d))
        grid = f.Grid(bytes(d), t)
        layers = f.decode_layers(bytes(d), t)
        cmap, cwdh = f.read_cmap(bytes(d)), f.cwdh_pos(bytes(d))
        ocell = f.Grid(orig, f.parse_tex(orig))
        # ru_font.build turns a glyph over within the whole grid step when the cell is not the original's
        step = 0 if (ocell.w, ocell.h) == (grid.w, grid.h) else 1
        clean = [Image.new('L', img.size, 0) for img in layers]
        own = {i for c, i in cmap.items() if 0x400 <= c < 0x500 or c == 0x2116}
        for i in sorted(own):
            layer, (x, y, _, _) = grid.box(i)
            box = (x, y, x + grid.w + step, y + grid.h + step)
            clean[layer].paste(layers[layer].crop(box), box[:2])
        for i, pos in cwdh.items():
            if i not in own:
                d[pos:pos + 3] = bytes(3)
        layers = clean
        ogrid_layers = f.decode_layers(orig, f.parse_tex(orig))
        ocmap = f.read_cmap(orig)
        h_cell = ocell.cell(ogrid_layers, ocmap[ord('H')])
        h_box = h_cell.point(lambda p: 255 if p > 110 else 0).getbbox()
        for code in (NOTE, ARROW):
            i = cmap.get(code)
            if step == 0 or code in ocmap or i is None or list(cmap.values()).count(i) != 1:
                continue
            cell, metrics = draw_sign(code, grid.w + 1, grid.h + 1, grid.base, h_box[3] - h_box[1], stem_of(h_cell))
            layer, (x, y, _, _) = grid.box(i)
            layers[layer].paste(cell.transpose(Image.FLIP_TOP_BOTTOM), (x, y))
            struct.pack_into('<bBb', d, cwdh[i], *metrics)
            print(name, 'drew', hex(code), metrics)
        per = t['size'] // t['layers']
        for n, img in enumerate(layers):
            d[t['data'] + n * per: t['data'] + (n + 1) * per] = f.encode_layer(img, t['w'], t['h'])
        open(os.path.join(out_dir, name), 'wb').write(d)
        print(name)


if __name__ == '__main__':
    main(*sys.argv[1:4])
