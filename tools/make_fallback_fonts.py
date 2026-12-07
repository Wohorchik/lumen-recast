"""Write stand-in nn::pl shared fonts from the Windows system fonts, for when the console's own fonts cannot be extracted.

The console's shared fonts come from its firmware (tools/extract_fonts.py). When that is not possible, for example
because the keys file is older than the firmware, this tool builds the six files the runtime serves
(runtime/ov_system.c font_files) from fonts Windows ships, read-only from C:\\Windows\\Fonts:

    0-standard                       segoeui.ttf, else arial.ttf
    1-chinese-simplified             msyh.ttc, first face
    2-chinese-simplified-extension   msyh.ttc, first face (the console's extension font adds rare Han glyphs)
    3-chinese-traditional            msjh.ttc, first face
    4-korean                         malgun.ttf
    5-nintendo-extension             seguisym.ttf (the console's font holds the controller button glyphs; these do not
                                     match them, so button prompts drawn from it look wrong)

Each file is a BFTTF as in the pl shared memory: every big-endian 32-bit word XORed with the console's key, word 0 the
decoded magic 0x7f9a0218, word 1 the font size, then the sfnt font padded to 4 bytes (tools/vendor/macnativegames/
extract_shared_fonts.py bfttf_size reads the same layout). manifest.json says "source": "windows-fallback"; the runtime
logs once that it serves these instead of the console's fonts. The output is the user's local copy of Windows fonts:
it stays outside the repository.

usage: make_fallback_fonts.py --out <dir> [--fonts C:\\Windows\\Fonts]
"""
import argparse
import hashlib
import io
import json
import struct
import sys
from pathlib import Path

from fontTools.ttLib import TTCollection

BFTTF_DECODED_MAGIC = 0x7f9a0218
BFTTF_KEY = 0x49621806   # the console's obfuscation key: an encoded file starts with 0x36f81a1e
SFNT_MAGICS = (0x00010000, 0x4f54544f)
# (type index, type name, candidate files in order of preference)
FONTS = (
    (0, 'standard', ('segoeui.ttf', 'arial.ttf')),
    (1, 'chinese-simplified', ('msyh.ttc',)),
    (2, 'chinese-simplified-extension', ('msyh.ttc',)),
    (3, 'chinese-traditional', ('msjh.ttc',)),
    (4, 'korean', ('malgun.ttf',)),
    (5, 'nintendo-extension', ('seguisym.ttf',)),
)


def sfnt_bytes(path):
    """The font as a single sfnt: a .ttc gives its first face, a .ttf/.otf is taken as it is."""
    data = path.read_bytes()
    if data[:4] == b'ttcf':
        out = io.BytesIO()
        TTCollection(io.BytesIO(data))[0].save(out)
        data = out.getvalue()
    if struct.unpack_from('>I', data, 0)[0] not in SFNT_MAGICS:
        sys.exit(f'{path}: not a TrueType/OpenType font')
    return data + b'\0' * (-len(data) % 4)


def bfttf(font):
    words = struct.unpack(f'>{len(font) // 4}I', font)
    head = (BFTTF_DECODED_MAGIC ^ BFTTF_KEY, len(font) ^ BFTTF_KEY)
    return struct.pack(f'>{2 + len(words)}I', *head, *(w ^ BFTTF_KEY for w in words))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--fonts', type=Path, default=Path('C:/Windows/Fonts'))
    args = ap.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    report = []
    for index, kind, candidates in FONTS:
        src = next((args.fonts / n for n in candidates if (args.fonts / n).is_file()), None)
        if not src:
            sys.exit(f'{kind}: none of {", ".join(candidates)} in {args.fonts}')
        font = sfnt_bytes(src)
        data = bfttf(font)
        name = f'{index}-{kind}.bfttf'
        (args.out / name).write_bytes(data)
        report.append(dict(type=kind, file=name, from_file=src.name, bfttf_bytes=len(data), font_bytes=len(font),
                           sha256=hashlib.sha256(data).hexdigest()))
        print(f'{name}: {src.name}, {len(font)} bytes')
    manifest = dict(status='pass', source='windows-fallback',
                    integrity='BFTTF header decodes to an sfnt font; not the console\'s fonts', fonts=report)
    (args.out / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    print(f'written: {args.out}')


if __name__ == '__main__':
    main()
