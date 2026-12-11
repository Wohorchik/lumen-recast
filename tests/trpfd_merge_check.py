"""runtime/trpfd_merge.c against tools/trpfd_unlist.py: the C merge must give the same lists as unlist(mode='move') on
a synthetic table (with loose entries already present, repeated hashes in the inputs, a hash the game lacks), and the
same on a real arc/data.trpfd when one is given (--trpfd FILE, --paths FILE with RomFS paths of mod files).
usage: python tests/trpfd_merge_check.py --clang CLANG [--trpfd data.trpfd --paths paths.txt]"""
import argparse, os, random, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, '..', 'tools'))
from trpfd_unlist import build, parse, unlist
from za_trpfs import fnv64

ap = argparse.ArgumentParser(); ap.add_argument('--clang', required=True)
ap.add_argument('--trpfd'); ap.add_argument('--paths'); ap.add_argument('--hashes', help='decimal path hashes, one per line')
a = ap.parse_args()
tmp = tempfile.mkdtemp(); exe = os.path.join(tmp, 'm.exe')
subprocess.check_call([a.clang, '-O1', '-Wall', '-Wextra', '-o', exe, os.path.join(here, 'trpfd_merge_main.c'),
                       os.path.join(here, '..', 'runtime', 'trpfd_merge.c')])


def run(game_bytes, hashes, name):
    src, hs, out = (os.path.join(tmp, name + s) for s in ('.in', '.txt', '.out'))
    open(src, 'wb').write(game_bytes); open(hs, 'w').write('\n'.join(str(h) for h in hashes))
    if os.path.exists(out): os.remove(out)
    r = subprocess.run([exe, src, hs, out], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    moved, absent, size = map(int, r.stdout.split())
    return moved, absent, (open(out, 'rb').read() if size else None)


def same(c, py, label):
    for k in ('h', 'fi', 'names', 'pi', 'h4', 'fi5'):
        assert c[k] == py[k], '%s: list %s differs' % (label, k)


def check(game, hashes, label):
    gb = build(game); g = parse(gb)
    want, hit, miss = unlist(g, {h: 'x' for h in hashes}, 'move')
    moved, absent, out = run(gb, hashes, label)
    assert moved == len(hit) and absent == len(miss), (label, moved, len(hit), absent, len(miss))
    if hit: same(parse(out), parse(build(want)), label)
    else: assert out is None
    print(label, 'ok: moved', moved, 'absent', absent)


random.seed(7)
paths = ['p/%d.bntx' % i for i in range(400)]
hs = sorted(fnv64(p) for p in paths)
game = {'h': hs, 'names': [b'pack%d' % i for i in range(5)], 'pi': [(i, 4 + i) for i in range(5)],
        'fi': [(random.randrange(5), 4) for _ in hs], 'h4': [], 'fi5': []}
check(game, [fnv64(paths[3]), fnv64(paths[77]), fnv64('new/file.bin')], 'no-loose')
check(game, [fnv64('new/file.bin')], 'nothing-listed')
game2 = dict(game); game2['h4'] = sorted([5, 10 ** 15, 2 ** 63]); game2['fi5'] = [(1, 16), (2, 16), (3, 16)]
check(game2, [fnv64(paths[i]) for i in range(0, 400, 7)] + [10 ** 15, 5], 'with-loose')
check(game2, [fnv64(p) for p in paths], 'all')
if a.trpfd:
    gb = open(a.trpfd, 'rb').read(); g = parse(gb)
    hashes = [fnv64(l.strip()) for l in open(a.paths, encoding='utf-8') if l.strip()] if a.paths else []
    if a.hashes: hashes += [int(l) for l in open(a.hashes) if l.strip().isdigit()]
    hashes += random.sample(g['h'], 300)
    want, hit, miss = unlist(g, {h: 'x' for h in hashes}, 'move')
    moved, absent, out = run(gb, sorted(set(hashes)), 'real')
    assert moved == len(hit) and absent == len(miss), (moved, len(hit), absent, len(miss))
    same(parse(out), parse(build(want)), 'real'); print('real table ok: moved', moved, 'absent', absent, len(out), 'bytes')
print('trpfd_merge check ok')
