"""Button prompt images for Pokemon Legends: Z-A: keyboard and mouse (pc), PlayStation (ps, ps-label) and Xbox (xbox,
xbox-label) versions of the icon_key_* textures (and two menu tags with a button baked in) of the game's UI layout archives, drawn here, as a table
runtime/ui_icons.c reads.

  python tools/make_za_icons.py survey <romfs.bin> <index.json> <survey.json> [--ooz FOLDER]   (needs ooz, for Oodle)
  python tools/make_za_icons.py make <survey.json> <style> <out.bin> [--png <sheet.png>]
  python tools/make_za_icons.py all <romfs.bin> <index.json> <out folder> [--ooz FOLDER]   (survey + every style)

survey reads the game's UI archives (tools/za_trpfs.py), and writes, for each icon_key_* image, its format, size, block
height, FNV-1a hash and bytes: it is the only step that reads game data, and stays under build/. make draws the images of a
style over the originals' shape (the game tints them: the red channel is the glyph, black on white, the green channel the
silhouette) and writes them in the originals' block-linear layout. Nothing of the game is in this file.
Styles: pc (the keyboard defaults of runtime/input_map.c, KEYS below), ps (a PlayStation pad by position: the Switch A,
the east button, is Circle), ps-label (by label: A is Cross), xbox (an Xbox pad by position, pad_layout = nintendo: the
Switch A, the east button, is labelled B, so A shows B and X shows Y), xbox-label (by label, pad_layout = xbox or auto:
A shows A). all writes ui-icons-<style>.bin for every style into one folder (installer/prepare_za.py runs it), and
deletes its survey, the only file with the game's bytes.
"""
import functools
import json
import os
import struct
import sys
import tempfile

from PIL import Image, ImageChops, ImageDraw, ImageFont, ImageOps

SS = 8   # supersampling of the drawing
FONT_FILES = ('C:/Windows/Fonts/segoeuib.ttf', 'C:/Windows/Fonts/arialbd.ttf', 'C:/Windows/Fonts/verdanab.ttf',
              '/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf', '/usr/share/fonts/TTF/DejaVuSans-Bold.ttf')
FNV_OFF, FNV_PRIME = 0xcbf29ce484222645, 0x100000001b3


def fnv64(b):
    return functools.reduce(lambda h, c: ((h ^ c) * FNV_PRIME) & (2 ** 64 - 1), b, FNV_OFF)


# ---- block-linear layout (Tegra X1), 1 << (layout & 7) GOBs per block
def gob(xb, y, wg, bh):
    return ((y // (8 * bh)) * 512 * bh * wg + (xb // 64) * 512 * bh + ((y % (8 * bh)) // 8) * 512
            + ((xb % 64) // 32) * 256 + ((y % 8) // 2) * 64 + ((xb % 32) // 16) * 32 + (y % 2) * 16 + (xb % 16))


def deswizzle(data, w, h, bpe, bh):
    wg = (w * bpe + 63) // 64
    out = bytearray(w * h * bpe)
    for y in range(h):
        for x in range(w):
            s = gob(x * bpe, y, wg, bh)
            out[(y * w + x) * bpe:(y * w + x + 1) * bpe] = data[s:s + bpe]
    return bytes(out)


def swizzle(lin, w, h, bpe, bh, out):
    wg = (w * bpe + 63) // 64
    for y in range(h):
        for x in range(w):
            s = gob(x * bpe, y, wg, bh)
            out[s:s + bpe] = lin[(y * w + x) * bpe:(y * w + x + 1) * bpe]


# ---- BC4 / BC5
def bc4_decode(b):
    a0, a1 = b[0], b[1]
    idx = int.from_bytes(b[2:8], 'little')
    if a0 > a1:
        pal = [a0, a1] + [((7 - i) * a0 + i * a1) // 7 for i in range(1, 7)]
    else:
        pal = [a0, a1] + [((5 - i) * a0 + i * a1) // 5 for i in range(1, 5)] + [0, 255]
    return [pal[(idx >> (3 * i)) & 7] for i in range(16)]


def bc4_encode(v):
    lo, hi = min(v), max(v)
    if lo == hi:
        return bytes([hi, lo]) + bytes(6)
    pal = [hi, lo] + [((7 - i) * hi + i * lo) // 7 for i in range(1, 7)]
    idx = 0
    for k, x in enumerate(v):
        best = min(range(8), key=lambda j: abs(pal[j] - x))
        idx |= best << (3 * k)
    return bytes([hi, lo]) + idx.to_bytes(6, 'little')


def plane_blocks(img):
    """16-value lists, in block order, of an 'L' image."""
    w, h = img.size
    px = img.load()
    for by in range((h + 3) // 4):
        for bx in range((w + 3) // 4):
            yield [px[min(bx * 4 + i % 4, w - 1), min(by * 4 + i // 4, h - 1)] for i in range(16)]


def decode_planes(raw, e):
    w, h, bh = e['w'], e['h'], 1 << (e['lay'] & 7)
    bpe = 16 if e['fmt'] == 0x1e01 else 8
    lin = deswizzle(raw, (w + 3) // 4, (h + 3) // 4, bpe, bh)
    R, G = Image.new('L', (w, h)), Image.new('L', (w, h))
    bw = (w + 3) // 4
    for n in range(bw * ((h + 3) // 4)):
        bx, by = n % bw, n // bw
        r = bc4_decode(lin[n * bpe:n * bpe + 8])
        g = bc4_decode(lin[n * bpe + 8:n * bpe + 16]) if bpe == 16 else r
        for i in range(16):
            x, y = bx * 4 + i % 4, by * 4 + i // 4
            if x < w and y < h:
                R.putpixel((x, y), r[i])
                G.putpixel((x, y), g[i])
    return R, G


def encode_planes(R, G, e, raw):
    w, h, bh = e['w'], e['h'], 1 << (e['lay'] & 7)
    bpe = 16 if e['fmt'] == 0x1e01 else 8
    rb = list(plane_blocks(R))
    gb = list(plane_blocks(G)) if bpe == 16 else None
    lin = b''.join(bc4_encode(rb[n]) + (bc4_encode(gb[n]) if gb else b'') for n in range(len(rb)))
    out = bytearray(raw)
    swizzle(lin, (w + 3) // 4, (h + 3) // 4, bpe, bh, out)
    return bytes(out)


# ---- the survey
def survey(romfs_bin, index_json, out_json, ooz_path=None):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # za_trpfs, from any working folder
    if ooz_path:
        sys.path.insert(0, ooz_path)
    try:
        import ooz
    except ImportError:
        sys.exit('survey needs the ooz module (Oodle decompressor). Fetch it with shader-prep/ooz_fetch.py '
                 'and pass its folder as the ooz path.')
    from za_trpfs import Trpfs
    fs = Trpfs(romfs_bin, index_json)
    out = {}
    for i, nm in enumerate(fs.names):
        if not nm.startswith('arc/uidata') or not nm.endswith('.arc.trpak'):
            continue
        for _, c, s, p in fs.trpak(i):
            b = ooz.decompress(p, s) if c == 3 else p
            if b[:4] != b'SARC':
                continue
            for name, a, e in sarc(b):
                if name.endswith('.bntx'):
                    for tn, info in bntx_icons(b[a:e]).items():
                        out.setdefault(tn, info)
    json.dump(out, open(out_json, 'w'))
    print(f'{len(out)} icon images')


def sarc(b):
    hl, dof = struct.unpack_from('<H', b, 4)[0], struct.unpack_from('<I', b, 12)[0]
    n = struct.unpack_from('<H', b, hl + 6)[0]
    nameb = hl + 12 + 16 * n + 8
    for i in range(n):
        _, fl, s, e = struct.unpack_from('<IIII', b, hl + 12 + 16 * i)
        no = nameb + (fl & 0xffffff) * 4
        yield b[no:b.index(b'\0', no)].decode(), dof + s, dof + e


def bntx_icons(d):
    out = {}
    count, table = struct.unpack_from('<IQ', d, 0x24)
    for k in range(count):
        info = struct.unpack_from('<Q', d, table + 8 * k)[0]
        at = struct.unpack_from('<Q', d, info + 0x60)[0]
        name = d[at + 2:at + 2 + struct.unpack_from('<H', d, at)[0]].decode()
        if not (name.startswith('icon_key_') or name in BAKED):
            continue
        size, = struct.unpack_from('<I', d, info + 0x50)
        fmt, = struct.unpack_from('<I', d, info + 0x1c)
        w, h = struct.unpack_from('<II', d, info + 0x24)
        lay, = struct.unpack_from('<I', d, info + 0x34)
        mips, = struct.unpack_from('<H', d, info + 0x16)
        st = struct.unpack_from('<Q', d, struct.unpack_from('<Q', d, info + 0x70)[0])[0]
        raw = d[st:st + size]
        out[name] = dict(fmt=fmt, w=w, h=h, lay=lay, size=size, mips=mips, hash=fnv64(raw), raw=raw.hex())
    return out


# ---- drawing
def font(px):
    for f in FONT_FILES:
        try:
            return ImageFont.truetype(f, px)
        except OSError:
            continue
    return ImageFont.load_default(px)   # Pillow's own scalable font (10.1 and later): letters stay readable


class Canvas:
    """A glyph plane drawn at SS times its size: white ground, black marks."""
    def __init__(self, w, h):
        self.w, self.h = w, h
        self.img = Image.new('L', (w * SS, h * SS), 255)
        self.d = ImageDraw.Draw(self.img)

    def done(self):
        return self.img.resize((self.w, self.h), Image.LANCZOS)

    def text(self, s, box, ink=0, lo=6, hi=16):
        x0, y0, x1, y1 = (v * SS for v in box)
        px = hi * SS
        while px > lo * SS:
            f = font(px)
            b = self.d.textbbox((0, 0), s, font=f)
            if b[2] - b[0] <= (x1 - x0) * 0.92 and b[3] - b[1] <= (y1 - y0) * 0.92:
                break
            px -= SS // 2
        f = font(px)
        b = self.d.textbbox((0, 0), s, font=f)
        cx, cy = (x0 + x1) / 2 - (b[0] + b[2]) / 2, (y0 + y1) / 2 - (b[1] + b[3]) / 2
        self.d.text((cx, cy), s, font=f, fill=ink)

    def line(self, pts, width, ink=0):
        self.d.line([(x * SS, y * SS) for x, y in pts], fill=ink, width=int(width * SS), joint='curve')

    def poly(self, pts, ink=0, outline=None, width=2):
        P = [(x * SS, y * SS) for x, y in pts]
        if outline is None:
            self.d.polygon(P, fill=ink)
        else:
            self.d.line(P + [P[0]], fill=outline, width=int(width * SS), joint='curve')

    def ellipse(self, box, ink=0, ring=None):
        b = [v * SS for v in box]
        if ring is None:
            self.d.ellipse(b, fill=ink)
        else:
            self.d.ellipse(b, outline=ink, width=int(ring * SS))

    def rrect(self, box, r, ink=0, ring=None):
        b = [v * SS for v in box]
        if ring is None:
            self.d.rounded_rectangle(b, r * SS, fill=ink)
        else:
            self.d.rounded_rectangle(b, r * SS, outline=ink, width=int(ring * SS))


def sym(cv, kind, box):
    x0, y0, x1, y1 = box
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    r = min(x1 - x0, y1 - y0) * 0.30
    t = max(2.0, r * 0.38)
    if kind == 'cross':
        cv.line([(cx - r, cy - r), (cx + r, cy + r)], t)
        cv.line([(cx - r, cy + r), (cx + r, cy - r)], t)
    elif kind == 'circle':
        cv.ellipse((cx - r * 1.05, cy - r * 1.05, cx + r * 1.05, cy + r * 1.05), ring=t)
    elif kind == 'square':
        cv.rrect((cx - r, cy - r, cx + r, cy + r), 1, ring=t)
    elif kind == 'triangle':
        k = r * 1.2
        cv.poly([(cx, cy - k), (cx + k, cy + k * 0.8), (cx - k, cy + k * 0.8)], outline=0, width=t)
    elif kind == 'options':   # three bars
        for dy in (-r * 0.7, 0, r * 0.7):
            cv.line([(cx - r, cy + dy), (cx + r, cy + dy)], t * 0.7)
    elif kind == 'create':    # the touch pad / share glyph: a bar over an arrow
        cv.rrect((cx - r * 1.1, cy - r * 0.8, cx + r * 1.1, cy + r * 0.8), 1.5, ring=t * 0.7)
    elif kind == 'view':      # Xbox View: two overlapping windows
        k = r * 0.75
        cv.rrect((cx - r * 1.1, cy - r * 0.9, cx + r * 1.1 - k, cy + r * 0.9 - k), 1, ring=t * 0.6)
        cv.rrect((cx - r * 1.1 + k, cy - r * 0.9 + k, cx + r * 1.1, cy + r * 0.9), 1, ink=0)
    elif kind == 'mouse_l' or kind == 'mouse_r' or kind == 'mouse_m':
        mw, mh = (x1 - x0) * 0.30, (y1 - y0) * 0.44
        cv.rrect((cx - mw, cy - mh, cx + mw, cy + mh), mw * 0.9, ring=1.4)
        cv.line([(cx - mw, cy - mh * 0.15), (cx + mw, cy - mh * 0.15)], 1.0)
        cv.line([(cx, cy - mh), (cx, cy - mh * 0.15)], 1.0)
        if kind == 'mouse_l':
            cv.poly([(cx - mw + 1, cy - mh + 2.5), (cx - 0.8, cy - mh + 1.2), (cx - 0.8, cy - mh * 0.15 - 0.6),
                     (cx - mw + 1, cy - mh * 0.15 - 0.6)])
        elif kind == 'mouse_r':
            cv.poly([(cx + mw - 1, cy - mh + 2.5), (cx + 0.8, cy - mh + 1.2), (cx + 0.8, cy - mh * 0.15 - 0.6),
                     (cx + mw - 1, cy - mh * 0.15 - 0.6)])
        else:
            cv.rrect((cx - 1.3, cy - mh + 1.5, cx + 1.3, cy - mh * 0.3), 1)
    elif kind == 'mouse_move':
        mw, mh = (x1 - x0) * 0.30, (y1 - y0) * 0.44
        cv.rrect((cx - mw, cy - mh, cx + mw, cy + mh), mw * 0.9, ring=1.4)
        cv.line([(cx - mw, cy - mh * 0.15), (cx + mw, cy - mh * 0.15)], 1.0)
        cv.line([(cx, cy - mh), (cx, cy - mh * 0.15)], 1.0)
    else:
        raise KeyError(kind)


def label(cv, spec, box):
    kind, s = spec
    if kind == 'text':
        cv.text(s, box)
    else:
        sym(cv, s, box)


# role -> (kind, string) for each style. Kinds: text, or a symbol of sym().
KEYS = {
    'A': ('text', 'E'), 'B': ('text', 'SHIFT'), 'X': ('text', 'SPACE'), 'Y': ('sym', 'mouse_l'),
    'L': ('text', 'Q'), 'R': ('text', 'R'), 'ZL': ('sym', 'mouse_r'), 'ZR': ('text', 'F'),
    'PLUS': ('text', 'TAB'), 'MINUS': ('text', 'M'),
    'LEFT': ('text', '1'), 'UP': ('text', '2'), 'RIGHT': ('text', '3'), 'DOWN': ('text', '4'),
    'LSTICK': ('text', 'WASD'), 'RSTICK': ('sym', 'mouse_move'), 'LCLICK': ('text', 'CTRL'), 'RCLICK': ('text', 'C'),
}


def ps_keys(by_label):
    k = {'L': ('text', 'L1'), 'R': ('text', 'R1'), 'ZL': ('text', 'L2'), 'ZR': ('text', 'R2'),
         'PLUS': ('sym', 'options'), 'MINUS': ('sym', 'create'),
         'LSTICK': ('text', 'L'), 'RSTICK': ('text', 'R'), 'LCLICK': ('text', 'L3'), 'RCLICK': ('text', 'R3')}
    faces = (('cross', 'circle', 'square', 'triangle') if by_label else ('circle', 'cross', 'triangle', 'square'))
    k.update({r: ('sym', s) for r, s in zip('A B X Y'.split(), faces)})
    return k


def xbox_keys(by_label):
    """An Xbox pad: LB RB LT RT, Menu (three bars) and View, LS and RS for the stick presses. by_label puts each Switch
    letter on the button labelled with it (pad_layout xbox or auto); else the Nintendo layout plays the pad by position,
    the Switch A on the east button, which an Xbox pad labels B."""
    k = {'L': ('text', 'LB'), 'R': ('text', 'RB'), 'ZL': ('text', 'LT'), 'ZR': ('text', 'RT'),
         'PLUS': ('sym', 'options'), 'MINUS': ('sym', 'view'),
         'LSTICK': ('text', 'L'), 'RSTICK': ('text', 'R'), 'LCLICK': ('text', 'LS'), 'RCLICK': ('text', 'RS')}
    faces = ('A', 'B', 'X', 'Y') if by_label else ('B', 'A', 'Y', 'X')
    k.update({r: ('text', s) for r, s in zip('A B X Y'.split(), faces)})
    return k


STYLES = {'pc': KEYS, 'ps': ps_keys(False), 'ps-label': ps_keys(True), 'xbox': xbox_keys(False),
          'xbox-label': xbox_keys(True)}
# the d-pad arrows already read as PlayStation and Xbox ones
KEEP_ARROWS = ('ps', 'ps-label', 'xbox', 'xbox-label')

# image -> (role(s), silhouette). 'keep' the original's, 'key' a rounded square for keys (pc only).
ICONS = {
    'icon_key_a_00^t': ('A', 'key'), 'icon_key_b_00^t': ('B', 'key'), 'icon_key_x_00^t': ('X', 'key'),
    'icon_key_y_00^t': ('Y', 'key'), 'icon_key_y_hold_00^t': ('Y', 'keep'),
    'icon_key_l_00^t': ('L', 'keep'), 'icon_key_r_00^t': ('R', 'keep'), 'icon_key_zl_00^t': ('ZL', 'keep'),
    'icon_key_zr_00^t': ('ZR', 'keep'), 'icon_key_zl_keep_00^t': ('ZL', 'keep'), 'icon_key_zr_keep_00^t': ('ZR', 'keep'),
    'icon_key_plus_00^t': ('PLUS', 'key'), 'icon_key_plus_01^t': ('PLUS', 'key'), 'icon_key_minus_00^t': ('MINUS', 'key'),
    'icon_key_up_00^t': ('UP', 'dpad'), 'icon_key_down_00^t': ('DOWN', 'dpad'), 'icon_key_left_00^t': ('LEFT', 'dpad'),
    'icon_key_right_00^t': ('RIGHT', 'dpad'),
    'icon_key_stick_l_00^t': ('LSTICK', 'keep'), 'icon_key_stick_r_00^t': ('RSTICK', 'keep'),
    'icon_key_stick_r_01^t': ('RSTICK', 'keep'), 'icon_key_stick_r_02^t': ('RSTICK', 'keep'),
    'icon_key_stick_l_push_00^t': ('LCLICK', 'keep'), 'icon_key_stick_r_push_00^t': ('RCLICK', 'keep'),
    'icon_key_l_ol_00^t': ('L', 'keep'), 'icon_key_r_ol_00^t': ('R', 'keep'),
    'icon_key_lr_00^t': ('L+R', 'keep'), 'icon_key_zlzr_00^t': ('ZL+ZR', 'keep'),
    'icon_key_tenkey_leftright_00^t': ('LEFT+RIGHT', 'pair'), 'icon_key_tenkey_updown_00^t': ('UP+DOWN', 'pair'),
    'main_menu_guide_icon_00^t': ('ZR', 'baked'), 'main_menu_guide_icon_01^t': ('PLUS', 'baked'),
}
# Menu tags with a button baked into the picture (ZR beside two arrows, Plus beside a compass): only the button's own
# letters are redrawn. image -> (the dark shape's inside to clear, the box of the new glyph), pixels of the image.
BAKED = {
    'main_menu_guide_icon_00^t': ((25, 14, 49, 31), (25, 12, 49, 31)),
    'main_menu_guide_icon_01^t': ((37, 11, 52, 26), (34, 8, 54, 29)),
}


def key_silhouette(w, h):
    cv = Canvas(w, h)
    cv.d.rectangle((0, 0, w * SS, h * SS), fill=0)
    cv.rrect((1.5, 1.5, w - 1.5, h - 1.5), 6, ink=255)
    return cv.done()


def draw_icon(name, e, keys, style, R0, G0):
    roles, sil = ICONS[name]
    w, h = e['w'], e['h']
    if sil == 'baked':
        clear, box = BAKED[name]
        cv = Canvas(box[2] - box[0], box[3] - box[1])
        label(cv, keys[roles], (0, 0, cv.w, cv.h))
        glyph = Image.new('L', (w, h), 0)
        glyph.paste(ImageOps.invert(cv.done()), box[:2])   # white on the dark shape
        R = R0.copy()
        R.paste(0, clear)
        return ImageChops.lighter(R, glyph), G0
    if sil in ('dpad', 'pair') and style in KEEP_ARROWS:
        return None
    cv = Canvas(w, h)
    rs = roles.split('+') if '+' in roles else [roles]
    if name.endswith('_ol_00^t'):   # the thick outline of the pointer prompt
        cv.rrect((0.5, 0.5, w - 0.5, h - 0.5), 8, ink=0)
        cv.rrect((4, 4, w - 4, h - 4), 5, ink=255)
        label(cv, keys[rs[0]], (6, 6, w - 6, h - 6))
    elif len(rs) == 2:
        label(cv, keys[rs[0]], (2, 2, w / 2 - 1, h - 2))
        label(cv, keys[rs[1]], (w / 2 + 1, 2, w - 2, h - 2))
    else:
        top = 2 if h <= 32 else 5   # the taller images (32x40) have their marks in the lower part
        label(cv, keys[rs[0]], (3, top + (h - 32 if h > 32 else 0) // 2, w - 3, top + min(h, 32) - 4 + (h - 32 if h > 32 else 0) // 2))
    R = cv.done()
    G = G0
    if sil == 'key' and style == 'pc':
        G = key_silhouette(w, h)
    elif sil == 'dpad' and style == 'pc':
        G = key_silhouette(w, h)
    elif sil == 'pair' and style == 'pc':
        G = Image.new('L', (w, h), 0)
        for x0 in (0, w // 2):
            part = key_silhouette(w // 2, h)
            G.paste(part, (x0, 0))
    if sil == 'dpad' and style in KEEP_ARROWS:
        return None
    if sil == 'pair' and style in KEEP_ARROWS:
        return None
    return R, G


def make(survey_json, style, out_bin, sheet=None):
    icons = json.load(open(survey_json))
    keys = STYLES[style]
    entries, tiles = [], []
    for name in sorted(ICONS):
        if name not in icons:
            print('missing in the survey:', name)
            continue
        e = icons[name]
        raw = bytes.fromhex(e['raw'])
        R0, G0 = decode_planes(raw, e)
        drawn = draw_icon(name, e, keys, style, R0, G0)
        if not drawn:
            continue
        R, G = drawn
        data = encode_planes(R, G, e, raw)
        nvn = 0x4B if e['fmt'] == 0x1e01 else 0x49
        entries.append(struct.pack('<QIIII', e['hash'], nvn, e['w'], e['h'], e['size']) + data + bytes(-e['size'] % 8))
        tiles.append((name, R, G, R0, G0))
    with open(out_bin, 'wb') as f:
        f.write(b'ZAICONS1' + struct.pack('<II', len(entries), 0) + b''.join(entries))
    print(f'{style}: {len(entries)} images -> {out_bin}')
    if sheet:
        cols, cw, ch = 6, 4 * 70, 86
        sh = Image.new('RGB', (cols * cw, ((len(tiles) + cols - 1) // cols) * ch), (70, 70, 90))
        d = ImageDraw.Draw(sh)
        for i, (name, R, G, R0, G0) in enumerate(tiles):
            x, y = (i % cols) * cw, (i // cols) * ch
            for k, im in enumerate((R0, G0, R, G)):
                sh.paste(im.convert('RGB').resize((64, 64 * im.height // im.width)), (x + k * 70, y))
            d.text((x, y + 66), name[9:], fill=(255, 255, 0))
        sh.save(sheet)


def make_all(romfs_bin, index_json, out_dir, ooz_path=None, styles=None):
    """Every style's table into out_dir (ui-icons-<style>.bin), each written whole under a temporary name first, so a
    failed run leaves the tables of an earlier one. The survey, with the game's own bytes, goes to a temporary file
    that is deleted at the end. Returns the styles written."""
    styles = list(styles or STYLES)
    os.makedirs(out_dir, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix='za-icons-survey-', suffix='.json', dir=out_dir)
    os.close(fd)
    try:
        survey(romfs_bin, index_json, tmp, ooz_path)
        for style in styles:
            final = os.path.join(out_dir, f'ui-icons-{style}.bin')
            make(tmp, style, final + '.tmp')
            os.replace(final + '.tmp', final)
    finally:
        for p in [tmp] + [os.path.join(out_dir, f'ui-icons-{s}.bin.tmp') for s in styles]:
            try:
                os.remove(p)
            except OSError:
                pass
    return styles


if __name__ == '__main__':
    a = sys.argv[1:]
    ooz_dir = None
    if '--ooz' in a:   # as in make_za_places.py; a fourth plain argument still works
        at = a.index('--ooz')
        if at + 1 >= len(a):
            raise SystemExit(__doc__)
        ooz_dir = a[at + 1]
        del a[at:at + 2]
    if ooz_dir is None and len(a) > 4 and a[0] in ('survey', 'all'):
        ooz_dir = a[4]
    if len(a) > 3 and a[0] == 'survey':
        survey(a[1], a[2], a[3], ooz_dir)
    elif len(a) > 3 and a[0] == 'all':
        make_all(a[1], a[2], a[3], ooz_dir)
    elif len(a) > 3 and a[0] == 'make':
        make(a[1], a[2], a[3], a[a.index('--png') + 1] if '--png' in a else None)
    else:
        raise SystemExit(__doc__)
