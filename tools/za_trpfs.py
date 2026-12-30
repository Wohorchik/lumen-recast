"""Reader for the Z-A (Trinity engine) RomFS archive arc/data.trpfs + arc/data.trpfd.

Layout as found in the 2.0.2 dump (no game data in this file):
  data.trpfs: "ONEPACK\\0", u64 offset of the TRPFS index, then packs back to back; the index (a FlatBuffer
    table {file_hashes:[u64], file_offsets:[u64]}) gives each pack's offset (the pack hash is FNV-1a 64 of the pack
    name).
  data.trpfd: FlatBuffer {hashes:[u64] (every file), pack_names:[string], file_info:[{pack_index u64 @8}], pack_info:
    [{size u64, file_count u32}]}. Pack names have no slashes in them ("arc/uidatacmn_opguide...").
  a pack is a TRPAK FlatBuffer {file_hashes:[u64], file_entry:[{compress_type i8, file_size u64, byte_buffer}]}.
Usage: python tools/za_trpfs.py <romfs.bin> <index.json> list|dump <regex> <outdir>
"""
import json
import re
import struct
import sys

FNV_OFF, FNV_PRIME, M64 = 0xcbf29ce484222645, 0x100000001b3, 2 ** 64 - 1


def fnv64(s):
    h = FNV_OFF
    for c in s.encode():
        h = ((h ^ c) * FNV_PRIME) & M64
    return h


class FB:
    def __init__(self, d):
        self.d = d

    def u32(self, o):
        return struct.unpack_from('<I', self.d, o)[0]

    def root(self):
        return self.u32(0)

    def field(self, t, i):
        d = self.d
        vt = t - struct.unpack_from('<i', d, t)[0]
        vl = struct.unpack_from('<H', d, vt)[0]
        if 4 + 2 * i >= vl:
            return None
        o = struct.unpack_from('<H', d, vt + 4 + 2 * i)[0]
        return t + o if o else None

    def vec(self, p):          # p: position of the offset field -> (start, count)
        v = p + self.u32(p)
        return v + 4, self.u32(v)


class Trpfs:
    def __init__(self, romfs_bin, index_json):
        with open(index_json, encoding='utf-8-sig') as f:
            idx = json.load(f)
        ent = {e['path']: e for e in idx['files']}
        self.f = open(romfs_bin, 'rb')
        self.base = ent['arc/data.trpfs']['offset']
        fd = ent['arc/data.trpfd']
        self.f.seek(fd['offset'])
        d = self.fd = FB(self.f.read(fd['size']))
        t = d.root()
        s, n = d.vec(d.field(t, 1))
        self.names = []
        for k in range(n):
            e = s + 4 * k
            p = e + d.u32(e)
            self.names.append(d.d[p + 4:p + 4 + d.u32(p)].decode())
        s, n = d.vec(d.field(t, 3))
        self.pack_size = []
        for k in range(n):
            e = s + 4 * k
            self.pack_size.append(struct.unpack_from('<Q', d.d, d.field(e + d.u32(e), 0))[0])
        self.f.seek(self.base + 8)
        tail = struct.unpack('<Q', self.f.read(8))[0]
        self.f.seek(self.base + tail)
        x = FB(self.f.read(int(self.pack_size and 2 * 8 * len(self.names) + 4096)))
        t = x.root()
        s, n = x.vec(x.field(t, 0))
        hashes = struct.unpack_from('<%dQ' % n, x.d, s)
        s, n = x.vec(x.field(t, 1))
        offs = struct.unpack_from('<%dQ' % n, x.d, s)
        self.off = dict(zip(hashes, offs))

    def packs_of(self, hashes):
        """file hash -> pack index, for those of `hashes` the game lists (data.trpfd)."""
        d = self.fd
        t = d.root()
        s, n = d.vec(d.field(t, 0))
        every = struct.unpack_from('<%dQ' % n, d.d, s)
        info, _ = d.vec(d.field(t, 2))
        out = {}
        for k, h in enumerate(every):
            if h in hashes:
                e = info + 4 * k
                pack = d.field(e + d.u32(e), 0)
                out[h] = struct.unpack_from('<Q', d.d, pack)[0] if pack else 0
        return out

    def pack_offset(self, name):
        return self.off[fnv64(name)]

    def pack_bytes(self, i):
        self.f.seek(self.base + self.pack_offset(self.names[i]))
        return self.f.read(self.pack_size[i])

    def trpak(self, i):
        """[(file_hash, compress_type, file_size, payload)] of pack i."""
        b = FB(self.pack_bytes(i))
        t = b.root()
        s, n = b.vec(b.field(t, 0))
        hs = struct.unpack_from('<%dQ' % n, b.d, s)
        s, n = b.vec(b.field(t, 1))
        out = []
        for k in range(n):
            e = s + 4 * k
            ft = e + b.u32(e)
            ct = b.field(ft, 1)
            ctype = struct.unpack_from('<b', b.d, ct)[0] if ct else -1
            fs = b.field(ft, 3)
            size = struct.unpack_from('<Q', b.d, fs)[0] if fs else 0
            bp = b.field(ft, 4)
            vs, vn = b.vec(bp) if bp else (0, 0)
            out.append((hs[k], ctype, size, b.d[vs:vs + vn]))
        return out


if __name__ == '__main__':
    fs = Trpfs(sys.argv[1], sys.argv[2])
    rx = re.compile(sys.argv[4]) if len(sys.argv) > 4 else re.compile('.')
    for i, nm in enumerate(fs.names):
        if rx.search(nm):
            print(i, nm, fs.pack_size[i])
