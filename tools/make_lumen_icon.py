"""Draws the Lumen Recast icon (runtime/lumen.ico) and a preview sheet.

Own artwork: a luminous open ring in teal and gold on a twilight-blue rounded square, with a four-point spark in the
gap. The colours follow the launcher background. Drawn with Pillow only; no game or third-party art.

usage: python tools/make_lumen_icon.py [out.ico] [preview.png]
"""
import io
import math
import struct
import sys

from PIL import Image, ImageChops, ImageDraw, ImageFilter

SIZES = (16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
TEAL, GOLD = (52, 224, 200), (246, 205, 112)


def lerp(a, b, t):
    return tuple(round(a[i] + (b[i] - a[i]) * t) for i in range(3))


def gradient(size, c0, c1, vertical=True, diag=False):
    w = h = size
    base = Image.new('RGB', (w, h))
    px = base.load()
    for y in range(h):
        for x in range(w):
            t = (x + y) / (w + h - 2) if diag else (y / (h - 1) if vertical else x / (w - 1))
            if diag:
                t = min(1.0, max(0.0, (t - 0.28) / 0.5))
            px[x, y] = lerp(c0, c1, t)
    return base


def draw(px_size, simple=False):
    S = 1024
    img = Image.new('RGBA', (S, S), (0, 0, 0, 0))
    # rounded square, twilight gradient with a soft glow behind the ring
    mask = Image.new('L', (S, S), 0)
    ImageDraw.Draw(mask).rounded_rectangle((24, 24, S - 24, S - 24), radius=210, fill=255)
    bg = gradient(S, (38, 56, 112), (10, 16, 42))
    glow = Image.new('L', (S, S), 0)
    ImageDraw.Draw(glow).ellipse((212, 232, 812, 832), fill=90)
    glow = glow.filter(ImageFilter.GaussianBlur(120))
    bg = Image.composite(Image.new('RGB', (S, S), (60, 120, 170)), bg, glow)
    img.paste(bg, (0, 0), mask)

    # the ring: an open arc, wide for small sizes
    cx, cy, r = 512, 540, 290
    width = 120 if simple else 92
    a0, a1 = 52, 322           # degrees, clockwise from the right; the gap faces the upper right
    arc = Image.new('L', (S, S), 0)
    d = ImageDraw.Draw(arc)
    box = (cx - r, cy - r, cx + r, cy + r)
    d.arc(box, a0, a1, fill=255, width=width)
    for a in (a0, a1):          # round caps
        x = cx + (r - width / 2) * math.cos(math.radians(a))
        y = cy + (r - width / 2) * math.sin(math.radians(a))
        d.ellipse((x - width / 2, y - width / 2, x + width / 2, y + width / 2), fill=255)
    ring_col = gradient(S, TEAL, GOLD, diag=True)
    if not simple:
        halo = arc.filter(ImageFilter.GaussianBlur(34))
        img.paste(Image.composite(Image.new('RGB', (S, S), TEAL), Image.new('RGB', (S, S), (0, 0, 0)), halo)
                  .point(lambda v: v), (0, 0), ImageChops.multiply(halo, mask).point(lambda v: v * 6 // 10))
    img.paste(ring_col, (0, 0), ImageChops.multiply(arc, mask))
    # a lighter core along the ring
    if not simple:
        core = Image.new('L', (S, S), 0)
        ImageDraw.Draw(core).arc((cx - r + 10, cy - r + 10, cx + r - 10, cy + r - 10), a0 + 4, a1 - 4, fill=120, width=26)
        core = core.filter(ImageFilter.GaussianBlur(5))
        img.paste(Image.new('RGB', (S, S), (255, 255, 240)), (0, 0), ImageChops.multiply(core, mask))

    # the spark in the gap
    sx, sy = cx + 250, cy - 330
    big = 150 if simple else 128
    pts = []
    for k in range(8):
        rad = big if k % 2 == 0 else big * 0.2
        ang = math.radians(-90 + k * 45)
        pts.append((sx + rad * math.cos(ang), sy + rad * math.sin(ang)))
    spark = Image.new('L', (S, S), 0)
    ImageDraw.Draw(spark).polygon(pts, fill=255)
    if not simple:
        sg = spark.filter(ImageFilter.GaussianBlur(26))
        img.paste(Image.new('RGB', (S, S), GOLD), (0, 0), sg.point(lambda v: min(255, v * 2)))
    img.paste(Image.new('RGB', (S, S), (255, 250, 225)), (0, 0), spark)
    return img.resize((px_size, px_size), Image.LANCZOS)


def write_ico(path, images):
    out = [struct.pack('<HHH', 0, 1, len(images))]
    blobs, off = [], 6 + 16 * len(images)
    for im in images:
        b = io.BytesIO()
        im.save(b, 'PNG')
        data = b.getvalue()
        w = im.width
        out.append(struct.pack('<BBBBHHII', 0 if w >= 256 else w, 0 if w >= 256 else w, 0, 0, 1, 32, len(data), off))
        blobs.append(data)
        off += len(data)
    open(path, 'wb').write(b''.join(out) + b''.join(blobs))


def main():
    ico = sys.argv[1] if len(sys.argv) > 1 else 'lumen.ico'
    prev = sys.argv[2] if len(sys.argv) > 2 else 'lumen-icon-preview.png'
    images = [draw(s, simple=s <= 32) for s in SIZES]
    write_ico(ico, images)
    sheet = Image.new('RGBA', (256 + 20 + 128 + 20 + 64 + 20 + 32 + 20 + 16 + 20, 276), (236, 236, 236, 255))
    x = 10
    for s in (256, 128, 64, 32, 16):
        im = images[SIZES.index(s)]
        sheet.paste(im, (x, 10 + (256 - s) // 2), im)
        x += s + 20
    sheet.save(prev)
    print('wrote', ico, 'sizes', SIZES)


if __name__ == '__main__':
    main()
