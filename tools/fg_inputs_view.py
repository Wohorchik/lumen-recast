"""Pictures of a frame generation inputs dump (TOTK_FG_INPUTS_DUMP, runtime/vk_fg_inputs.c).

    python tools/fg_inputs_view.py <folder> [frame] [--mv-range PIXELS]

Reads fg_<frame>_meta.txt, fg_<frame>_depth.f32 and fg_<frame>_mv.f16 (the newest frame in the folder when none is
given) and writes beside them:
    fg_<frame>_depth.png  the depth, near bright and far dark (reversed or not, as the meta says), stretched over the
                          values the frame holds
    fg_<frame>_mv.png     the motion vectors: x in red, y in green, 128 for none, +-PIXELS (default 8) to 0 and 255
and prints the meta's camera lines and the vectors' range. The HUD-less pictures are PNGs already
(fg_<frame>_hudless.png at the game's size, fg_<frame>_window.png in the window's size and bars). Standard library only.
"""
import argparse
import re
import struct
import sys
import zlib
from pathlib import Path


def write_png(path, w, h, rows):
    """rows: h bytes objects of w RGB pixels."""
    raw = b''.join(b'\0' + r for r in rows)

    def chunk(kind, data):
        c = struct.pack('>I', len(data)) + kind + data
        return c + struct.pack('>I', zlib.crc32(kind + data) & 0xffffffff)

    png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
    png += chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b'')
    Path(path).write_bytes(png)


def read_meta(path):
    meta = {}
    for line in Path(path).read_text().splitlines():
        if line.startswith('#') or not line.strip():
            continue
        key, _, rest = line.partition(' ')
        meta[key] = rest
    return meta


def drawn_size(meta):
    m = re.search(r'drawn (\d+) (\d+)', meta.get('images', ''))
    if not m:
        raise SystemExit('meta: no drawn size')
    return int(m.group(1)), int(m.group(2))


def depth_png(src, dst, w, h, inverted):
    data = Path(src).read_bytes()
    if len(data) < w * h * 4:
        raise SystemExit(f'{src}: {len(data)} bytes, want {w * h * 4}')
    vals = struct.unpack(f'<{w * h}f', data[:w * h * 4])
    finite = [v for v in vals if v == v and abs(v) != float('inf')]
    lo, hi = (min(finite), max(finite)) if finite else (0.0, 1.0)
    span = hi - lo or 1.0
    rows = []
    for y in range(h):
        row = bytearray()
        for v in vals[y * w:(y + 1) * w]:
            t = (v - lo) / span if v == v else 0.0
            g = int(255 * (t if inverted else 1 - t) + 0.5)
            g = max(0, min(255, g))
            row += bytes((g, g, g))
        rows.append(bytes(row))
    write_png(dst, w, h, rows)
    return lo, hi


def mv_png(src, dst, w, h, rng):
    data = Path(src).read_bytes()
    if len(data) < w * h * 4:
        raise SystemExit(f'{src}: {len(data)} bytes, want {w * h * 4}')
    vals = struct.unpack(f'<{w * h * 2}e', data[:w * h * 4])
    rows, mx = [], 0.0
    for y in range(h):
        row = bytearray()
        for x in range(w):
            vx, vy = vals[2 * (y * w + x)], vals[2 * (y * w + x) + 1]
            mx = max(mx, abs(vx), abs(vy))
            r = max(0, min(255, int(128 + 127 * vx / rng)))
            g = max(0, min(255, int(128 + 127 * vy / rng)))
            row += bytes((r, g, 128))
        rows.append(bytes(row))
    write_png(dst, w, h, rows)
    return mx


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('folder')
    ap.add_argument('frame', nargs='?')
    ap.add_argument('--mv-range', type=float, default=8.0)
    a = ap.parse_args(argv)
    folder = Path(a.folder)
    frame = a.frame
    if frame is None:
        found = sorted(int(m.group(1)) for p in folder.glob('fg_*_meta.txt')
                       if (m := re.match(r'fg_(\d+)_meta\.txt$', p.name)))
        if not found:
            print(f'{folder}: no fg_<frame>_meta.txt', file=sys.stderr)
            return 1
        frame = str(found[-1])
    base = folder / f'fg_{frame}'
    meta = read_meta(f'{base}_meta.txt')
    w, h = drawn_size(meta)
    inverted = meta.get('depth_inverted', '1').strip() == '1'
    lo, hi = depth_png(f'{base}_depth.f32', f'{base}_depth.png', w, h, inverted)
    mx = mv_png(f'{base}_mv.f16', f'{base}_mv.png', w, h, a.mv_range)
    print(f'frame {frame}: {w}x{h}; depth {lo:.6g}..{hi:.6g}; largest vector component {mx:.3g} px')
    for key in ('camera', 'near', 'jitter', 'reset', 'hudless', 'window'):
        if key in meta:
            print(f'{key} {meta[key]}')
    print(f'wrote {base}_depth.png and {base}_mv.png')
    return 0


if __name__ == '__main__':
    sys.exit(main())
