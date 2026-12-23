"""Developer tool: makes data/fonts-skel from finished fonts.

A skeleton keeps only the glyphs this project drew (Cyrillic and the numero sign). Everything else is written from
scratch as blank: the sheets start empty and only the cells of our glyphs are copied over, and every other width entry
is zero. So no pixel of the game's fonts, of another font pack, or of an unused glyph slot can stay behind.
ru_font.build() copies the game's own glyphs back from the player's RomFS.

usage: python make_font_skeletons.py <finished fonts dir> <original game fonts dir> <out dir>
"""
import os
import sys

from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..'))
import ru_font as f  # noqa: E402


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
        per = t['size'] // t['layers']
        for n, img in enumerate(layers):
            d[t['data'] + n * per: t['data'] + (n + 1) * per] = f.encode_layer(img, t['w'], t['h'])
        open(os.path.join(out_dir, name), 'wb').write(d)
        print(name)


if __name__ == '__main__':
    main(*sys.argv[1:4])
