"""trpfd_unlist: a synthetic table round-trips, hashes of mod files leave lists 0/2 and (mode move) join lists 4/5,
sorted, with the game's pack info; an absent pack_index field stays 0."""
import os, sys
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'tools'))
from trpfd_unlist import build, parse, unlist
from za_trpfs import fnv64

paths = ['a/x.bntx', 'b/y.bntx', 'c/z.bin']
game = {'h': sorted(fnv64(p) for p in paths), 'names': [b'p0', b'p1'], 'pi': [(0, 4), (1, 4)], 'h4': [], 'fi5': []}
game['fi'] = [(i % 2, 4) for i in range(3)]
g = parse(build(game)); assert g['h'] == game['h'] and g['fi'] == game['fi']
o, hit, miss = unlist(g, {fnv64('a/x.bntx'): 'a/x.bntx', fnv64('new.bin'): 'new.bin'}, 'move')
assert hit == [fnv64('a/x.bntx')] and miss == [fnv64('new.bin')]
o = parse(build(o)); assert len(o['h']) == 2 and o['h4'] == hit and len(o['fi5']) == 1
assert fnv64('a/x.bntx') not in o['h']
r, _, _ = unlist(g, {fnv64('a/x.bntx'): 'a'}, 'remove'); assert r['h4'] == [] and len(r['h']) == 2
print('trpfd_unlist check ok')
