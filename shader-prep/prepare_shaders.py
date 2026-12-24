"""First-run shader preparation for the Pokemon Legends: Z-A PC port (2026-11-27). Optional and run once; off unless
started.

Without it, the game translates each shader and builds each pipeline the first time a scene needs it. That costs
freezes of 0.1-2.6 s on a first run. With it, about a minute before the first start does that work for the
shaders players have met.

What ships:
- data/za-shader-list.bin: shader code hashes plus the bind state each was used with (texture types, formats,
  vertex attribute types). No shader code and no game data.
- ooz/ooz.pyd: the Oodle decompressor from pyooz 0.0.8 (GPLv3), fetched on the player's PC by tools/ooz_fetch.py.

What it does, on your own game files only:
1. Reads arc/data.trpfs straight from romfs/romfs.bin (no index.json needed) and decompresses its packs with
   ooz.dll.
2. Finds the shader containers (BNSH) there and in the game's main module (exefs/main, the engine's own shaders) and
   picks the shaders whose code hash is on the list.
3. Writes seed-programs.bin and seed-answers.bin next to lumen.exe.
4. Runs `lumen.exe --prepare-shaders`. It translates every listed variant into shader-cache/, writes
   shader-prepared.bin, and builds each stage library or compute pipeline once into the graphics driver's cache. Every
   later start prebuilds them in the background.
5. Deletes the two seed files. They hold shader code from your game files.

Needs Python 3.8+ (standard library only) and ooz.dll. Usage, from the game folder:
    python tools\\prepare_shaders.py [--game .] [--romfs romfs] [--list data\\za-shader-list.bin] [--ooz tools\\ooz.dll]
prepare-shaders.bat sets the same environment as run.bat and calls this script.
"""
import argparse
import ctypes
import hashlib
import os
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ANS_REC = 4 + 32 + 32 + 147 + 1          # runtime/gfx_shader.c ANS_REC
CONTROL = 0x880
CONTROL_MAGIC = bytes([0x34, 0x12, 0x76, 0x98])
STAGE = {'vs': 0, 'ps': 4, 'cs': 5}      # runtime/gfx.h GFX_STAGE_*
FNV_OFF, FNV_PRIME, M64 = 0xcbf29ce484222645, 0x100000001b3, 2 ** 64 - 1


def fnv64(s):
    h = FNV_OFF
    for c in s.encode():
        h = ((h ^ c) * FNV_PRIME) & M64
    return h


# ---------- RomFS: the files of a Nintendo RomFS image, by path
def romfs_files(path, want):
    """{path: (offset, size)} for the wanted paths, read from the RomFS header and metadata tables."""
    with open(path, 'rb') as f:
        h = struct.unpack('<10Q', f.read(0x50))
        if h[0] != 0x50:
            raise SystemExit('%s: not a RomFS image (header size %d)' % (path, h[0]))
        _, _, _, dmeta_off, dmeta_size, _, _, fmeta_off, fmeta_size, data_off = h
        f.seek(dmeta_off)
        dmeta = f.read(dmeta_size)
        f.seek(fmeta_off)
        fmeta = f.read(fmeta_size)

    def dir_path(off):
        parts = []
        while off != 0:
            parent, _, _, _, _, nlen = struct.unpack_from('<6I', dmeta, off)
            parts.append(dmeta[off + 24:off + 24 + nlen].decode('utf-8'))
            off = parent
        return '/'.join(reversed(parts))

    out, pos = {}, 0
    while pos + 32 <= len(fmeta):
        parent, _, doff, dsize, _, nlen = struct.unpack_from('<IIQQII', fmeta, pos)
        name = fmeta[pos + 32:pos + 32 + nlen].decode('utf-8')
        d = dir_path(parent)
        full = (d + '/' if d else '') + name
        if full in want:
            out[full] = (data_off + doff, dsize)
        pos += (32 + nlen + 3) & ~3
    return out


# ---------- FlatBuffers (as in tools/za_trpfs.py of the port repository)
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

    def vec(self, p):
        v = p + self.u32(p)
        return v + 4, self.u32(v)


class Trpfs:
    """arc/data.trpfs + arc/data.trpfd: every pack, read pack by pack."""

    def __init__(self, romfs_bin):
        files = romfs_files(romfs_bin, {'arc/data.trpfs', 'arc/data.trpfd'})
        if len(files) != 2:
            raise SystemExit('%s: arc/data.trpfs or arc/data.trpfd not found' % romfs_bin)
        self.f = open(romfs_bin, 'rb')
        self.base = files['arc/data.trpfs'][0]
        fd_off, fd_size = files['arc/data.trpfd']
        self.f.seek(fd_off)
        d = FB(self.f.read(fd_size))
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
        x = FB(self.f.read(2 * 8 * len(self.names) + 4096))
        t = x.root()
        s, n = x.vec(x.field(t, 0))
        hashes = struct.unpack_from('<%dQ' % n, x.d, s)
        s, n = x.vec(x.field(t, 1))
        offs = struct.unpack_from('<%dQ' % n, x.d, s)
        self.off = dict(zip(hashes, offs))

    def trpak(self, i):
        """[(compress_type, file_size, payload)] of pack i."""
        self.f.seek(self.base + self.off[fnv64(self.names[i])])
        b = FB(self.f.read(self.pack_size[i]))
        t = b.root()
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
            out.append((ctype, size, b.d[vs:vs + vn]))
        return out


class OozPyd:
    """ooz.pyd from pyooz 0.0.8, fetched by tools/ooz_fetch.py with the player's consent (hash-checked)."""
    def __init__(self, pyd):
        import importlib.util
        spec = importlib.util.spec_from_file_location('ooz', pyd)
        self.mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(self.mod)

    def decompress(self, payload, size):
        out = self.mod.decompress(payload, size)
        if len(out) != size:
            raise RuntimeError('ooz.pyd returned %d bytes, expected %d' % (len(out), size))
        return bytes(out)


class Ooz:
    def __init__(self, dll):
        self.lib = ctypes.CDLL(dll)
        fn = self.lib.ooz_decompress
        fn.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t]
        fn.restype = ctypes.c_int
        self.fn = fn

    def decompress(self, payload, size):
        # Kraken writes up to 64 bytes past the end of its target (ooz kraken.cpp SAFE_SPACE): an exact-size buffer
        # corrupts the heap (0xc0000374).
        out = ctypes.create_string_buffer(size + 64)
        n = self.fn(payload, len(payload), out, size)
        if n != size:
            raise RuntimeError('ooz returned %d, expected %d' % (n, size))
        return out.raw[:size]


# ---------- BNSH (as in tools/shader_census.py bnsh_shaders of the port repository)
def checked(data, offset, size):
    if offset < 0 or size < 0 or offset + size > len(data):
        raise ValueError('shader container range outside file')
    return data[offset:offset + size]


def bnsh_shaders(data):
    if data[:4] != b'BNSH' or checked(data, 12, 2) != b'\xff\xfe' or checked(data, 96, 4) != b'grsc':
        raise ValueError('unsupported BNSH header')
    size = struct.unpack_from('<I', data, 28)[0]
    data = checked(data, 0, size)
    count, variations = struct.unpack_from('<IQ', data, 124)
    checked(data, variations, count * 64)
    for i in range(count):
        program = struct.unpack_from('<Q', data, variations + i * 64 + 16)[0]
        checked(data, program, 56)
        for stage, relative in (('vs', 8), ('ps', 40), ('cs', 48)):
            offset = struct.unpack_from('<Q', data, program + relative)[0]
            if not offset:
                continue
            control_off, code_off, code_size, control_size = struct.unpack_from('<QQII', checked(data, offset + 8, 24))
            control = checked(data, control_off, control_size)
            code = checked(data, code_off, code_size)
            if len(control) < CONTROL:
                continue
            control = control[:CONTROL]
            if control[:4] != CONTROL_MAGIC:
                raise ValueError('NVN control section without its magic')
            c1, length = struct.unpack_from('<II', control, 0x700)
            actual = struct.unpack_from('<I', control, 0x714)[0]
            if actual != {'vs': 0, 'ps': 1, 'cs': 5}[stage] or not 0 <= c1 <= length <= len(code) or not length:
                raise ValueError('invalid NVN shader bounds or stage')
            yield stage, control, code


def code_hash(stage, control, code, length, c1):
    """runtime/gfx_shader.c build_code_hash."""
    return hashlib.sha256(struct.pack('<I', stage) + control + struct.pack('<Q', length) + code[:length] +
                          struct.pack('<I', len(c1)) + c1).digest()


# --all-defaults: how many of the list's common bind states every shader is also prepared for.
COMMON_STATES = 8


def common_states(recs, count):
    """The bind states the list's records use most, by stage: {stage: [160 bytes of texture types, image types and
    image formats, ...]}, most shaders first. Texture and image slots are the same across the game's materials, so a
    shader that is not on the list is very likely drawn with one of these; an unbound texture slot counts as 2D."""
    users = {}
    for r in recs:
        stage = struct.unpack_from('<I', r)[0]
        a = r[4 + 32 + 32:]
        state = bytes(v or 4 for v in a[:32]) + a[32:96]
        users.setdefault(stage, {}).setdefault(state, set()).add(r[4:36])
    return {stage: sorted(by, key=lambda k: -len(by[k]))[:count] for stage, by in users.items()}


def default_records(h, body, common):
    """Seed-answers records, priority 2, for one shader beyond the list: the default bind state (every texture a 2D
    one, float vertex inputs and colour outputs, runtime/nvn_api_obj.c prog_ahead) and the stage's common states.
    Answers outside a shader's use mask are dropped by the runtime, so states that differ only there are translated
    once. body is the program's seed-programs.bin entry."""
    stage = struct.unpack_from('<I', body)[0]
    local = [0, 0, 0]   # zero for graphics stages; compute: the control section's local size, 0 read as 1
    if stage == 5:
        local = [v or 1 for v in struct.unpack_from('<III', body, 12 + 32 + 0x748)]
    out = []
    for state in [bytes([4]) * 32 + bytes(64)] + common.get(stage, []):
        answers = state + bytes(32 + 8) + struct.pack('<HHHIB', *local, 0, 0)
        rec = struct.pack('<I', stage) + h + bytes(32) + answers + bytes([2])
        assert len(rec) == ANS_REC
        out.append(rec)
    return out


def read_list(path):
    b = open(path, 'rb').read()
    if b[:8] != b'TOTKSANS' or struct.unpack_from('<II', b, 8) != (1, ANS_REC):
        raise SystemExit('%s: not a shader list' % path)
    body = b[16:]
    return [body[i:i + ANS_REC] for i in range(0, len(body) - ANS_REC + 1, ANS_REC)]


PROGRESS_FILE = None


def progress(state):
    """Writes the latest state for the game's progress window (lumen.exe reads this file). Best effort."""
    print('PROGRESS ' + state, flush=True)
    if PROGRESS_FILE:
        try:
            with open(PROGRESS_FILE, 'w', encoding='utf-8') as f:
                f.write(state + '\n')
        except OSError:
            pass


# ---------- the game's main module (NSO0): the engine's own shaders are linked into it, not stored in the RomFS
def lz4_block(src, size):
    out = bytearray()
    i, n = 0, len(src)
    while i < n:
        token = src[i]
        i += 1
        lit = token >> 4
        if lit == 15:
            b = 255
            while b == 255:
                b = src[i]
                i += 1
                lit += b
        out += src[i:i + lit]
        i += lit
        if i >= n:
            break
        off = src[i] | src[i + 1] << 8
        i += 2
        match = token & 15
        if match == 15:
            b = 255
            while b == 255:
                b = src[i]
                i += 1
                match += b
        match += 4
        start = len(out) - off
        if not off or start < 0:
            raise ValueError('bad LZ4 offset')
        out += out[start:start + match] if off >= match else (out[start:] * (match // off + 1))[:match]
    if len(out) != size:
        raise ValueError('bad LZ4 length')
    return bytes(out)


def nso_data(path):
    """The decompressed rodata and data segments of an NSO."""
    with open(path, 'rb') as f:
        raw = f.read()
    if raw[:4] != b'NSO0':
        raise ValueError('not an NSO')
    flags = struct.unpack_from('<I', raw, 0xC)[0]
    for i in (1, 2):
        off, _, size = struct.unpack_from('<III', raw, 0x10 + i * 0x10)
        data = raw[off:off + struct.unpack_from('<I', raw, 0x60 + i * 4)[0]]
        yield lz4_block(data, size) if flags & (1 << i) else data


def main():
    ap = argparse.ArgumentParser(description='First-run shader preparation (Pokemon Legends: Z-A PC port)')
    ap.add_argument('--game', default=os.path.dirname(HERE), help='folder with lumen.exe')
    ap.add_argument('--romfs', default=os.environ.get('TOTK_ROMFS'), help='folder with romfs.bin')
    ap.add_argument('--exefs', default=os.environ.get('TOTK_EXEFS'), help='folder with the main module (default <game>/exefs)')
    ap.add_argument('--list', default=None, help='shader list (default <game>/data/za-shader-list.bin)')
    ap.add_argument('--ooz', default=None, help='ooz/ooz.pyd (fetched by tools/ooz_fetch.py) or an ooz.dll; default <game>/ooz/ooz.pyd')
    ap.add_argument('--all-defaults', action='store_true',
                    help='also prepare every shader of the game with the default and the list\'s common bind states')
    ap.add_argument('--common', type=int, default=COMMON_STATES,
                    help='with --all-defaults: how many common bind states per stage (default %(default)s)')
    ap.add_argument('--no-run', action='store_true', help='write the seed files only')
    ap.add_argument('--progress', default=None, help='file that always holds the latest state: "read i n", "translate", "done" or "error"')
    a = ap.parse_args()
    global PROGRESS_FILE
    PROGRESS_FILE = a.progress
    game = os.path.abspath(a.game)
    romfs = os.path.abspath(a.romfs or os.path.join(game, 'romfs'))
    exefs = os.path.abspath(a.exefs or os.path.join(game, 'exefs'))
    romfs_bin = romfs if romfs.lower().endswith('.bin') else os.path.join(romfs, 'romfs.bin')
    lst = a.list or os.path.join(game, 'data', 'za-shader-list.bin')
    if a.ooz is None:
        a.ooz = os.path.join(game, 'ooz', 'ooz.pyd')
    exe = os.path.join(game, 'lumen.exe')
    for p, what in ((romfs_bin, 'romfs.bin'), (lst, 'shader list'), (a.ooz, 'ooz.dll'), (exe, 'lumen.exe')):
        if not os.path.isfile(p):
            raise SystemExit('%s not found: %s' % (what, p))
    t0 = time.monotonic()
    recs = read_list(lst)
    want = {r[4:36] for r in recs}
    ooz = OozPyd(a.ooz) if a.ooz.lower().endswith('.pyd') else Ooz(a.ooz)
    fs = Trpfs(romfs_bin)
    progs, bad = {}, 0

    def take(d):
        """Keeps the wanted shaders of every BNSH container in d; returns the count of unreadable ones."""
        errors = 0
        pos = d.find(b'BNSH\0\0\0\0')
        while pos >= 0:
            size = 8
            try:
                size = max(struct.unpack_from('<I', d, pos + 28)[0], 8)
                for st, control, code in bnsh_shaders(d[pos:pos + size]):
                    stage = STAGE[st]
                    c1_off, length = struct.unpack_from('<II', control, 0x700)
                    c1 = code[c1_off:length]
                    h = code_hash(stage, control, code, length, c1)
                    if (h in want or a.all_defaults) and h not in progs:
                        progs[h] = struct.pack('<III', stage, length, len(c1)) + h + control + code[:length] + c1
            except Exception:
                errors += 1
            pos = d.find(b'BNSH\0\0\0\0', pos + size)
        return errors

    print('Reading the shaders from your game files (%d packs)...' % len(fs.names), flush=True)
    for i in range(len(fs.names)):
        if i % 200 == 0:   # progress lines for the splash window (run.bat and lumen.exe read them)
            progress('read %d %d' % (i, len(fs.names)))
        try:
            files = fs.trpak(i)
        except Exception:
            bad += 1
            continue
        for c, s, p in files:
            if c == 3:
                if s > (512 << 20):   # no shader container is that big; keeps memory bounded
                    continue
                try:
                    d = ooz.decompress(bytes(p), s)
                except Exception:
                    bad += 1
                    continue
            elif c == -1:
                d = bytes(p)
            else:
                continue
            bad += take(d)
    main_nso = os.path.join(exefs, 'main')
    if os.path.isfile(main_nso):
        try:
            for d in nso_data(main_nso):
                bad += take(d)
        except Exception as e:
            print('The shaders inside %s could not be read (%s)' % (main_nso, e), flush=True)
    else:
        print('No %s: the shaders built into the game executable are not prepared' % main_nso, flush=True)
    t1 = time.monotonic()
    found = len(want & progs.keys())
    if a.all_defaults:
        # every shader of the game, listed ones too: the list's own records stay first
        common = common_states(recs, a.common)
        have = set(r[:-1] for r in recs)
        extra = [r for h, body in progs.items() for r in default_records(h, body, common) if r[:-1] not in have]
        recs += extra
        print('%d more variants from the default and common bind states (--all-defaults)' % len(extra), flush=True)
    seeds = (os.path.join(game, 'seed-programs.bin'), os.path.join(game, 'seed-answers.bin'))
    with open(seeds[0], 'wb') as f:
        f.write(b'TOTKSPRG' + struct.pack('<II', 1, 0))
        for body in progs.values():
            f.write(body)
    with open(seeds[1], 'wb') as f:
        f.write(b'TOTKSANS' + struct.pack('<II', 1, ANS_REC))
        for r in recs:
            f.write(r)
    print('%d of %d listed shaders found in your game files (%d unreadable entries) in %.0f s; %d variants' %
          (found, len(want), bad, t1 - t0, len(recs)), flush=True)
    if a.no_run:
        return 0
    progress('translate')
    print('Translating and building them (lumen.exe --prepare-shaders)...', flush=True)
    r = subprocess.run([exe, '--prepare-shaders'], cwd=game)
    progress('done' if r.returncode == 0 else 'error')
    if r.returncode == 0:
        for p in seeds:
            try:
                os.remove(p)
            except OSError:
                pass
    print('lumen.exe --prepare-shaders: exit code %d; %.0f s in all' % (r.returncode, time.monotonic() - t0), flush=True)
    return r.returncode


if __name__ == '__main__':
    try:
        code = main()
    except SystemExit as e:
        if e.code not in (0, None):
            progress('error')   # the progress window closes on this state instead of waiting for its timeout
        raise
    except Exception:
        progress('error')
        raise
    sys.exit(code)
