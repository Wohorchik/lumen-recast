"""Compare raw D32 HiZ mip 1 with the preceding depth-target snapshot.

Pass a trigger-pair capture directory. Mip 0 in a compute snapshot may already
contain later geometry, so use depthrt_* captured before pyramid construction.
This reports evidence, not a universal assertion: later depth writes can also
change mip 1 before the compute snapshot. Requires numpy.
"""
import argparse
import json
import re
from pathlib import Path
import numpy as np


def load(path):
    m = re.search(r'_(\d+)x(\d+)_fmt(\d+)\.bin$', path.name)
    if not m or int(m[3]) not in (126, 130):
        raise ValueError(f'Expected a raw D32 or D32S8 depth plane: {path}')
    w, h = int(m[1]), int(m[2])
    data = np.fromfile(path, dtype='<f4')
    if data.size != w * h:
        raise ValueError(f'{path}: {data.size} floats, expected {w*h}')
    return data.reshape(h, w)


def compare(source, dest):
    h, w = dest.shape
    if source.shape != (h * 2, w * 2):
        raise ValueError('This check requires an exact even-sized 2:1 reduction')
    blocks = source.reshape(h, 2, w, 2)
    reduced = blocks.min(axis=(1, 3))
    top_left = source[::2, ::2]
    valid = np.isfinite(dest) & np.isfinite(reduced)
    informative = valid & (reduced != top_left)
    def ratio(a, mask):
        return float(np.count_nonzero((dest == a) & mask) / np.count_nonzero(mask)) if mask.any() else None
    return dict(pixels=int(valid.sum()), min_2x2_match=ratio(reduced, valid),
                top_left_match=ratio(top_left, valid), informative_pixels=int(informative.sum()),
                informative_min_match=ratio(reduced, informative),
                informative_top_left_match=ratio(top_left, informative))


def check(capture):
    direct = []
    for p in sorted(capture.glob('hiz_*_min_*.bin')):
        prefix = p.name.split('_min_')[0]
        sources = list(capture.glob(prefix + '_source_*.bin'))
        if len(sources) != 1:
            raise ValueError(f'Missing unique source for {p}')
        src = sources[0]
        direct.append(dict(source=src.name, dest=p.name, timing='immediately after reduction',
                           **compare(load(src), load(p))))
    if direct:
        return direct
    # Old captures do not guarantee that this is the reduction's actual input.
    # In particular never silently pair snapshots across frames.
    log = (capture/'passes.txt').read_text(encoding='utf-8', errors='replace')
    frames = {int(p): int(f) for p, f in re.findall(r'pass (\d+): render pass[^\n]*frame (\d+)', log)}
    sources = sorted((int(re.search(r'depthrt_(\d+)', p.name)[1]), p)
                     for p in capture.glob('depthrt_*_mip0_*.bin'))
    rows = []
    for p in sorted(capture.glob('depth_*_mip1_*.bin')):
        pass_no = int(re.search(r'depth_(\d+)', p.name)[1])
        before = [s for s in sources if s[0] < pass_no and frames.get(s[0]) == frames.get(pass_no)]
        if not before:
            continue
        src = before[-1][1]
        rows.append(dict(source=src.name, dest=p.name, timing='legacy snapshot; later writes possible',
                         **compare(load(src), load(p))))
    if not rows:
        raise ValueError('No mip-1 snapshot with a preceding depthrt source')
    return rows


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', type=Path)
    parser.add_argument('--out', type=Path)
    args = parser.parse_args()
    result = json.dumps(check(args.capture), indent=2)
    if args.out:
        args.out.write_text(result + '\n', encoding='utf-8')
    print(result)
