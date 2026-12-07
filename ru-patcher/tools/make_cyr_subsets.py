"""Developer tool: makes data/cyr/RobotoCondensed-<weight>-cyr.ttf, the Cyrillic letters (and the numero sign) of two
static Roboto Condensed fonts (Apache License 2.0), which ru_otf.py adds to the game's own UniversNext fonts.

usage: python make_cyr_subsets.py <RobotoCondensed-500.ttf> <RobotoCondensed-700.ttf> <out dir>
"""
import os
import sys

from fontTools import subset
from fontTools.ttLib import TTFont

# Basic Russian plus the letters of the other Slavic languages that Cyrillic bffnt skeletons carry: U+0400..045F, the
# Ukrainian Ґ ґ and the numero sign.
CODES = list(range(0x400, 0x460)) + [0x490, 0x491, 0x2116]


def main():
    for src, weight in ((sys.argv[1], '500'), (sys.argv[2], '700')):
        opts = subset.Options()
        opts.layout_features = []      # the game's own tables carry the layout; these glyphs are plain
        opts.hinting = False
        opts.notdef_outline = False
        opts.name_IDs = [0, 1, 2, 3, 4, 5, 6, 13, 14]    # copyright, names, the licence text and its address
        opts.legacy_kern = False
        opts.drop_tables += ['GDEF', 'GPOS', 'GSUB', 'kern', 'STAT', 'MVAR', 'HVAR', 'gasp', 'DSIG', 'prep', 'fpgm', 'cvt ']
        font = TTFont(src)
        sub = subset.Subsetter(opts)
        sub.populate(unicodes=CODES)
        sub.subset(font)
        out = os.path.join(sys.argv[3], 'RobotoCondensed-%s-cyr.ttf' % weight)
        os.makedirs(sys.argv[3], exist_ok=True)
        font.save(out)
        print(out, os.path.getsize(out), 'bytes,', len(font.getBestCmap()), 'code points')


if __name__ == '__main__':
    main()
