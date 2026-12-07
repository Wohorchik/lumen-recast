"""Mod layer for arc/data.trpfd: take the hashes of the files a mod replaces out of the game's pack lists so the
game reads the loose files from the mods folder.

Behaviour follows the approach used in Hexveil404/PokeZ-ARecomp and lucabravi/MonZaMac (both MIT); written
independently here.

usage: trpfd_unlist.py --game GAME.trpfd --mod ROMFS_ROOT [--mod ROMFS_ROOT ...] --out OUT.trpfd [--mode move|remove]
                       [--keep-mod-lists]

  ROMFS_ROOT   a mod's romfs folder (the one holding arc/, ui/, ...). Every file but arc/data.trpfd counts; its
               hash is FNV-1a 64 of the relative path with '/' separators.
  --mode move  (default) the hash leaves lists 0/2 (packed files) and joins lists 4/5 as a loose file
               {pack_index, 16}, the layout the HD Textures mod ships and the runtime serves.
  --mode remove  the hash is only dropped from lists 0/2.
  --keep-mod-lists  also keep entries a mod's own data.trpfd already has in lists 4/5 (kept by default only when
               the game has the hash).
One output trpfd serves all mods given: the game reads one overlay of arc/data.trpfd only.
"""
import argparse, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import flatbuffers
from za_trpfs import FB, fnv64


def _info(d, buf, tp):
    b = d.d
    vt = tp - struct.unpack_from('<i', b, tp)[0]
    vl, _ = struct.unpack_from('<HH', b, vt)
    off = [struct.unpack_from('<H', b, vt + 4 + 2 * i)[0] for i in range((vl - 4) // 2)]
    a = struct.unpack_from('<Q', b, tp + off[0])[0] if off[0] else 0
    c = struct.unpack_from('<I', b, tp + off[1])[0] if off[1] else 0
    return a, c


def parse(buf):
    d = FB(buf); t = d.root(); r = {}
    s, c = d.vec(d.field(t, 0)); r['h'] = list(struct.unpack_from('<%dQ' % c, buf, s))
    s, c = d.vec(d.field(t, 1)); r['names'] = []
    for k in range(c):
        e = s + 4 * k; p = e + d.u32(e); r['names'].append(buf[p + 4:p + 4 + d.u32(p)])
    for key, i in (('fi', 2), ('pi', 3), ('fi5', 5)):
        p = d.field(t, i)
        if p is None:
            r[key] = []; continue
        s, c = d.vec(p); r[key] = []
        for k in range(c):
            e = s + 4 * k; r[key].append(_info(d, buf, e + d.u32(e)))
    p = d.field(t, 4)
    if p is None:
        r['h4'] = []
    else:
        s, c = d.vec(p); r['h4'] = list(struct.unpack_from('<%dQ' % c, buf, s))
    return r


def build(r):
    b = flatbuffers.Builder(1 << 24); b.forceDefaults = True

    def info_vec(lst):
        offs = []
        for a, c in lst:
            b.StartObject(2); b.PrependUint64Slot(0, a, 0); b.PrependUint32Slot(1, c, 0); offs.append(b.EndObject())
        b.StartVector(4, len(offs), 4)
        for o in reversed(offs): b.PrependUOffsetTRelative(o)
        return b.EndVector()

    def u64_vec(l):
        b.StartVector(8, len(l), 8)
        for x in reversed(l): b.PrependUint64(x)
        return b.EndVector()

    so = [b.CreateString(n) for n in r['names']]
    b.StartVector(4, len(so), 4)
    for o in reversed(so): b.PrependUOffsetTRelative(o)
    names = b.EndVector()
    h = u64_vec(r['h']); fi = info_vec(r['fi']); pi = info_vec(r['pi'])
    h4 = u64_vec(r['h4']) if r['h4'] else None
    f5 = info_vec(r['fi5']) if r['fi5'] else None
    b.StartObject(6)
    b.PrependUOffsetTRelativeSlot(0, h, 0); b.PrependUOffsetTRelativeSlot(1, names, 0)
    b.PrependUOffsetTRelativeSlot(2, fi, 0); b.PrependUOffsetTRelativeSlot(3, pi, 0)
    if h4:
        b.PrependUOffsetTRelativeSlot(4, h4, 0); b.PrependUOffsetTRelativeSlot(5, f5, 0)
    b.Finish(b.EndObject()); return bytes(b.Output())


def mod_hashes(root):
    out = {}
    for dp, _, fs in os.walk(root):
        for f in fs:
            rel = os.path.relpath(os.path.join(dp, f), root).replace(os.sep, '/')
            if rel == 'arc/data.trpfd':
                continue
            out[fnv64(rel)] = rel
    return out


def unlist(game, hashes, mode='move'):
    """Returns (new table, hashes moved/removed, hashes the game lacks)."""
    assert len(game['h']) == len(game['fi'])
    idx = {h: i for i, h in enumerate(game['h'])}
    have4 = set(game['h4'])
    hit = sorted(h for h in hashes if h in idx)
    miss = [h for h in hashes if h not in idx and h not in have4]
    drop = {idx[h] for h in hit}
    out = dict(game)
    out['h'] = [h for i, h in enumerate(game['h']) if i not in drop]
    out['fi'] = [x for i, x in enumerate(game['fi']) if i not in drop]
    if mode == 'move' and hit:
        pairs = list(zip(game['h4'], game['fi5'])) + [(h, game['fi'][idx[h]]) for h in hit]
        pairs.sort(key=lambda p: p[0])
        out['h4'] = [p[0] for p in pairs]; out['fi5'] = [p[1] for p in pairs]
    return out, hit, miss


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--game', required=True); ap.add_argument('--mod', action='append', required=True)
    ap.add_argument('--out', required=True); ap.add_argument('--mode', choices=('move', 'remove'), default='move')
    a = ap.parse_args()
    game = parse(open(a.game, 'rb').read())
    hashes = {}
    for m in a.mod:
        mh = mod_hashes(m); print('mod %s: %d files' % (m, len(mh))); hashes.update(mh)
    out, hit, miss = unlist(game, hashes, a.mode)
    print('game lists 0/2: %d -> %d; %d unlisted (%s); %d files the game lacks (loose-only, left alone)'
          % (len(game['h']), len(out['h']), len(hit), a.mode, len(miss)))
    data = build(out)
    chk = parse(data)
    assert chk['h'] == out['h'] and chk['fi'] == out['fi'] and chk['names'] == game['names'] and chk['pi'] == game['pi']
    assert chk['h4'] == out['h4'] and chk['fi5'] == out['fi5']
    assert not (set(chk['h']) & set(hit))
    open(a.out, 'wb').write(data); print('wrote', a.out, len(data), 'bytes')


if __name__ == '__main__':
    main()
