"""runtime/trpfd_merge.c against ru-patcher/ru_patch.py trpfd_inplace (the method the game accepts): byte for byte,
on a synthetic table and on a real arc/data.trpfd when one is given (--trpfd FILE, --hashes FILE of decimal hashes).
usage: python tests/trpfd_merge_check.py --clang CLANG [--trpfd data.trpfd] [--hashes FILE]"""
import argparse, ast, os, random, struct, subprocess, sys, tempfile
here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, '..', 'tools'))
from trpfd_unlist import build, parse
from za_trpfs import FB, fnv64

# trpfd_inplace alone, without ru_patch.py's other requirements
_src = open(os.path.join(here, '..', 'ru-patcher', 'ru_patch.py'), encoding='utf-8').read()
_fn = [n for n in ast.parse(_src).body if isinstance(n, ast.FunctionDef) and n.name == 'trpfd_inplace']
_ns = {'struct': struct, 'FB': FB}
exec(compile(ast.Module(body=_fn, type_ignores=[]), 'ru_patch', 'exec'), _ns)

ap = argparse.ArgumentParser(); ap.add_argument('--clang', required=True)
ap.add_argument('--trpfd'); ap.add_argument('--hashes'); a = ap.parse_args()
tmp = tempfile.mkdtemp(); exe = os.path.join(tmp, 'm.exe')
subprocess.check_call([a.clang, '-O1', '-Wall', '-Wextra', '-o', exe, os.path.join(here, 'trpfd_merge_main.c'),
                       os.path.join(here, '..', 'runtime', 'trpfd_merge.c')])


def check(game, hashes, label):
    src, hs, out, hl = (os.path.join(tmp, label + s) for s in ('.in', '.txt', '.out', '.ru'))
    open(src, 'wb').write(game); open(hs, 'w').write('\n'.join(map(str, hashes))); open(hl, 'w').write(' '.join(map(str, hashes)))
    r = subprocess.run([exe, src, hs, out], capture_output=True, text=True)
    assert r.returncode == 0, r.stdout + r.stderr
    removed, absent, size = map(int, r.stdout.split())
    want, wr = _ns['trpfd_inplace'](game, hl)
    listed = set(parse(game)['h'])
    assert removed == wr and absent == len(set(hashes) - listed), (label, removed, wr, absent)
    if removed:
        got = open(out, 'rb').read()
        assert size == len(game) and got == want, label + ': differs from trpfd_inplace'
        assert not set(parse(got)['h']) & set(hashes)
    else:
        assert size == 0
    print(label, 'ok: removed', removed, 'absent', absent, 'size', len(game))


random.seed(7)
paths = ['p/%d.bntx' % i for i in range(400)]
hs = sorted(fnv64(p) for p in paths)
game = build({'h': hs, 'names': [b'pack%d' % i for i in range(5)], 'pi': [(i, 4 + i) for i in range(5)],
              'fi': [(random.randrange(5), 4) for _ in hs], 'h4': [], 'fi5': []})
check(game, [fnv64(paths[3]), fnv64(paths[77]), fnv64('new/file.bin')], 'some')
check(game, [fnv64('new/file.bin')], 'nothing-listed')
check(game, [fnv64(p) for p in paths], 'all')
if a.trpfd:
    real = open(a.trpfd, 'rb').read()
    hashes = [int(l) for l in open(a.hashes) if l.strip().isdigit()] if a.hashes else []
    check(real, hashes + random.sample(parse(real)['h'], 300), 'real')
print('trpfd_merge check ok')
