"""Assemble the release folder of docs/installer.md ("Release layout") from pinned downloads.

    .venv-py314\\Scripts\\python tools\\make_release.py --out build/release/LumenRecast [--zip build/release/LumenRecast.zip]
    .venv-py314\\Scripts\\python tools\\make_release.py --out build/release/LumenRecast --prove
    .venv-py314\\Scripts\\python tools\\make_release.py --out build/release/LumenRecast --zip build/release/LumenRecast.zip --sign

Needs Python 3.14 (tarfile reads the MSYS2 .zst packages), uv on PATH and network access on the first run. Downloads are
cached in toolchain/release-dl/ and checked against the sha256 in PINS; a mismatch stops the build. The folder holds:

    python/    python.org embeddable 3.14.9 + the packages of tools/requirements-installer.txt + tkinter (the Tcl/Tk 9.0
               files come out of the python.org installer's own component MSI, unpacked with msiexec /a and expand.exe;
               the installer is never run)
    llvm/      llvm-mingw, x86_64 only, the files clang and lld need to compile and link lumen.exe
    runtime/   libtotkrt.a and libtotkrt-v2.a (build_game.py --make-runtime-lib with llvm/, x86-64-v3 and v2), the
               runtime headers, romfs.c and patches.c (compiled per install), deps/ (headers and import
               libraries of SDL3, Opus, libvpx, Vulkan and VMA)
    bin/       totk_xlate.exe (+ .id), hactool.exe, SDL3.dll (upstream), libopus-0.dll, ninja.exe
    recomp/, tools/, data/, installer/, updater/, licenses/, LICENSE, THIRD_PARTY_NOTICES.md, lumen.ini.example
    data/pgo-<v>.profdata  build/pgo's execution profile of an update (tools/pgo.py) and its .json record: the
               install compiles that update's code and the runtime libraries with it
    VERSION    the repository's VERSION plus the commit, 0.1.0+973c626; the release string
    LumenRecast.exe        the launcher (launcher-lumen/); its --prepare mode runs installer/prepare_za.py

--prove compiles the generated C and links build/release-check/lumen.exe with nothing but the folder's python/, llvm/,
runtime/ and bin/ (PATH holds the Windows system directory and those), then runs lumen.exe --selftest there.

--sign (with --zip) also writes update-manifest.json and update-manifest.json.sig beside the zip, for the updater
(updater/lumen_updater.py, docs/updater.md): the private key comes from the environment variable
LUMEN_UPDATE_SIGNING_KEY (the PEM text, as in the Actions secret) or --sign-key FILE, never from the repository; the
manifest points at https://github.com/Wohorchik/lumen-recast/releases/download/<tag>/<zip name>, the tag being
v<VERSION> unless --release-tag says otherwise. Upload the zip, the two manifest files and the .sha256 to that release.
Without a key at hand, leave --sign out: .github/workflows/sign-update.yml signs the uploaded zip with the secret.

Both need one game version extracted and lifted first (tools/extract.py, recomp/gen.py): generated/v121 or, without
it, generated/v143, and for --prove its build/extracted/<version> (they are read, nothing is written to them). The
runtime library reads only what both versions' layout.h share (MOD_COUNT, MOD_MAIN_BASE), so either serves.

A release also needs build/xlate built from the current sources (tools/build_xlate.py); the script stops first if not.

The folder contains no code, data, text or assets of the game: check_content runs over it before the script finishes.
The execution profiles name the lifted functions by their address (f_<address>) and hold branch counts and
control-flow hashes of the generated C, nothing of the game's own bytes. Then the script checks that the files the
setup needs are there and that the folder's own python imports its modules (check_bundle_za).
"""
import argparse
import fnmatch
import hashlib
import http.client
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
import urllib.error
import urllib.request
import zipfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import build_game  # noqa: E402
import build_rust  # noqa: E402
import build_xlate  # noqa: E402
import check_content  # noqa: E402
import shader_list  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent
# build/, generated/, toolchain/ and refs/ live in the development tree. MAKE_RELEASE_MAIN points there when this script
# runs from the public repository (the Lumen Recast staging copy); unset, they sit next to the script's repository.
MAIN_ROOT = Path(os.environ['MAKE_RELEASE_MAIN']).resolve() if os.environ.get('MAKE_RELEASE_MAIN') else (ROOT / 'build').resolve().parent
XLATE_DIR = Path(os.environ['MAKE_RELEASE_XLATE']).resolve() if os.environ.get('MAKE_RELEASE_XLATE') else MAIN_ROOT / 'build' / 'xlate'
# build_game.py asks for an --expected file of 2.0.2 hashes; the release ships none, so the developer passes the one
# made from his own files (prepare_za.py's expected-local.json). It stays on this machine and is never copied into out.
EXPECTED = Path(os.environ['MAKE_RELEASE_EXPECTED']).resolve() if os.environ.get('MAKE_RELEASE_EXPECTED') else None
GAME = 'za'   # Pokemon Legends: Z-A (games/za); build_game.py defaults to totk
DL = MAIN_ROOT / 'toolchain' / 'release-dl'
WORK = MAIN_ROOT / 'toolchain' / 'release-work'   # unpacked downloads
PGO_DIR = MAIN_ROOT / 'build' / 'pgo'   # pgo-<version>.profdata + .json (tools/pgo.py merge)

MSYS2 = 'https://repo.msys2.org/mingw/ucrt64/'
SDL_VERSION = '3.4.18'
LLVM_VERSION = '20261020'
MNG_COMMIT = 'b75be8cfa704df3701e86130c8ced268e79d6b11'   # MacNativeGames, the shader list (refs/MacNativeGames)
# name: (url, sha256)
PINS = {
    'python-embed': ('https://www.python.org/ftp/python/3.14.9/python-3.14.9-embed-amd64.zip',
                     '3c01d7cfc666f746a6f064f60fb2156ab0ec464d3d738ab796371a46a9bb24a2'),
    'python-installer': ('https://www.python.org/ftp/python/3.14.9/python-3.14.9-amd64.exe',
                         'a247a0b612244a803f507b39fb7121e3602e4160d59c3b99d98e735289c53394'),
    'llvm-mingw': (f'https://github.com/mstorsjo/llvm-mingw/releases/download/{LLVM_VERSION}/'
                   f'llvm-mingw-{LLVM_VERSION}-ucrt-x86_64.zip',
                   'fd5462b7f5d93b2ff981fcd3f9c7e427e47f3203c64ea91c27bcc444eebd74cd'),
    'sdl3-dll': (f'https://github.com/libsdl-org/SDL/releases/download/release-{SDL_VERSION}/SDL3-{SDL_VERSION}-win32-x64.zip',
                 '75c2c0fc74e7d1206aaedc22893a35887332f4f85f5c8b74fddc10d177985f2c'),
    'sdl3-devel': (f'https://github.com/libsdl-org/SDL/releases/download/release-{SDL_VERSION}/SDL3-devel-{SDL_VERSION}-mingw.tar.gz',
                   '049b9dd711e3fb3f8d84feb998dfec54a75e17cf539c4a80ff4d058d839771cf'),
    'ninja': ('https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip',
              '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65'),
    'ninja-src': ('https://github.com/ninja-build/ninja/archive/refs/tags/v1.13.2.tar.gz',   # COPYING only
                  '974d6b2f4eeefa25625d34da3cb36bdcebe7fbce40f4c16ac0835fd1c0cbae17'),
    'opus': (MSYS2 + 'mingw-w64-ucrt-x86_64-opus-1.6.1-2-any.pkg.tar.zst',
             'bb114bcf26225f50f874497ebfd6b8224fff2a20bda3f8ee45cd07ce5f02657b'),
    'libvpx': (MSYS2 + 'mingw-w64-ucrt-x86_64-libvpx-1.17.0-1-any.pkg.tar.zst',
               '8ff6919dbb88ea26ce28d22fd81d6f0d6e200cf56a4dd81ffc2d33124fe98024'),
    'libvpx-src': ('https://github.com/webmproject/libvpx/archive/refs/tags/v1.17.0.tar.gz',   # LICENSE and PATENTS only
                   '1020f184046187baa2985dbde38e0691f49c44088bca7a1842b0236c6081dc0a'),
    'vulkan-headers': (MSYS2 + 'mingw-w64-ucrt-x86_64-vulkan-headers-1~1.4.363.0-1-any.pkg.tar.zst',
                       'be602b2657cace531316e78b1eda4087e8f7f84ebb877f08fba198a2db06406a'),
    'vulkan-loader': (MSYS2 + 'mingw-w64-ucrt-x86_64-vulkan-loader-1~1.4.363.0-1-any.pkg.tar.zst',   # import library only
                      '065076fe13d39ab97eea4740596426d5ae741b5044e48e1c9495d04835c92dbe'),
    'vma': (MSYS2 + 'mingw-w64-ucrt-x86_64-vulkan-memory-allocator-3.4.0-1-any.pkg.tar.zst',
            '44c81162337915afecda3185f66fd98268a54454580b2717080c9dfef57fe781'),
    'zstd': (MSYS2 + 'mingw-w64-ucrt-x86_64-zstd-1.5.7-2-any.pkg.tar.zst',   # static libzstd.a (runtime/romfs.c)
             'dbdb8427280046a2b41697780aa4c52983b708082b0da4755951dc3bea96ca89'),
}
# The component MSI inside the python.org installer that carries Tcl/Tk and tkinter (Burn names its payloads a0..a27).
TCLTK_PAYLOAD = ('a12', 'ac87609db3f715404dd41a989c2f1706ea1512f3d86217f938d11c63af8eb505')
SDL3_DLL_SHA256 = '2b4b128d8d510cc2d442693cf848c050d700d43dc667afe9e5fd82b0570d667e'   # SDL3.dll inside the SDL zip

# llvm-mingw: what clang and lld need to compile and link lumen.exe for x86_64-w64-mingw32 (dynamic LLVM, libc++, compiler-rt).
LLVM_BIN = {'clang.exe', 'clang++.exe', 'clang-23.exe', 'ld.lld.exe', 'llvm-ar.exe', 'llvm-ranlib.exe', 'llvm-nm.exe',
            'llvm-objdump.exe', 'llvm-objcopy.exe', 'llvm-strip.exe', 'llvm-readobj.exe', 'llvm-dlltool.exe',
            'llvm-rc.exe', 'llvm-cvtres.exe', 'llvm-windres.exe', 'llvm-wrapper.exe', 'mingw32-common.cfg',
            'x86_64-w64-windows-gnu.cfg', 'x86_64-pc-windows-gnu.cfg', 'x86_64-w64-mingw32-clang.exe',
            'x86_64-w64-mingw32-clang++.exe', 'libLLVM-23.dll', 'libclang-cpp.dll', 'libc++.dll', 'libunwind.dll',
            'libwinpthread-1.dll', 'libffi-8.dll'}
LLVM_SKIP_DIRS = {'aarch64-w64-mingw32', 'armv7-w64-mingw32', 'i686-w64-mingw32', 'busybox', 'python', 'share'}
LLVM_SKIP_SUFFIXES = {'.idl', '.tlb'}

# tools/ files copied from the repo into the release folder.
TOOLS_FILES = ['build_game.py', 'build_rust.py', 'build_shaders.py', 'button_icons.py', 'check_content.py', 'check_isa.py', 'extract.py',
               'hostmem.py', 'make_romfs_patches.py', 'ncz.py', 'pack_shader_cache.py',
               'romfs_index.py', 'shader_census.py', 'shader_list.py', 'code_patch.py',
               'exefs_patches.py', 'game_profile.py']
# Z-A's prepare (installer/prepare_za.py) imports these: NSZ unpacking and the ExeFS and RomFS extraction.
ZA_TOOLS_FILES = ['za_recon.py', 'extract_game_romfs.py', 'za_dlc.py',   # za_dlc: the optional DLC step
                  # the button prompts, the move places and the optional far houses mod, made from the player's RomFS
                  # (za_trpfs reads its packs)
                  'make_fallback_fonts.py',   # stand-ins for the console's system fonts, from the PC's Windows fonts
                  'make_za_icons.py', 'make_za_places.py', 'make_za_far_houses.py', 'za_trpfs.py']
# the first-start shader preparation (shader-prep/, copied next to lumen.exe by prepare_za.py): Z-A's own, not TotK's
# ooz is not shipped: GPLv3, and the project is MIT. prepare_za.py fetches ooz/ooz.pyd on the player's PC (ooz_fetch.py).
SHADER_PREP_FILES = ['prepare_shaders.py', 'ooz_fetch.py', 'za-shader-list.bin', 'pipeline-keys-starter.bin']
TOOLS_DIRS = ['vendor/macnativegames', 'data']   # data/: expected hashes
RUNTIME_SUFFIXES = {'.h', '.inc', '.ico'}   # .ico: the exe icons



def sha256_file(path):
    h = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            h.update(block)
    return h.hexdigest()


def fetch(name):
    """The pinned download, from the cache or the network, checked against its sha256."""
    url, want = PINS[name]
    DL.mkdir(parents=True, exist_ok=True)
    path = DL / Path(url.split('?')[0]).name.replace('%7E', '~')
    if name in ('tcl-linux-src', 'tk-linux-src'):
        path = DL / f'{name}-9.0.4.tar.gz'   # upstream archives have identical basenames
    if name == 'libvpx-src':
        path = DL / 'libvpx-1.17.0.tar.gz'
    if path.is_file():
        if sha256_file(path) == want:
            return path
        print(f'{path}: not the pinned file (a cut download or an older pin); downloading it again')
        path.unlink()
    # into <name>.part, renamed once complete: a cut connection leaves a .part that the next run resumes, never a
    # short file under the final name
    # A connection that stops sending raises after 60 s without data (the socket timeout covers each read) and the
    # download resumes from the .part, up to 20 times: without the timeout a stalled transfer waited forever.
    part = path.with_name(path.name + '.part')
    for attempt in range(20):
        have = part.stat().st_size if part.is_file() else 0
        print(f'download {url}' + (f' (resuming at {have} bytes)' if have else ''), flush=True)
        req = urllib.request.Request(url, headers={'Range': f'bytes={have}-'} if have else {})
        try:
            with urllib.request.urlopen(req, timeout=60) as r:
                if have and r.status != 206:   # the server ignored the range: start over
                    have = 0
                with open(part, 'ab' if have else 'wb') as f:
                    expected = r.length   # Content-Length of this answer (with a range: of the rest); None: not given
                    shutil.copyfileobj(r, f, 1 << 20)
                    got = f.tell() - have
            if expected is not None and got < expected:   # read(n) ends without an error when the connection is cut
                raise ConnectionError(f'cut after {got} of {expected} bytes')
            break
        except urllib.error.HTTPError as e:
            if e.code == 416:   # the .part already holds the whole file
                break
            if e.code < 500 or attempt == 19:
                raise
        except (OSError, http.client.HTTPException) as e:   # timeouts, resets, cut transfers
            if attempt == 19:
                raise
            print(f'  {type(e).__name__}: {e}; resuming', flush=True)
        time.sleep(min(30, 2 ** attempt))
    part.replace(path)
    got = sha256_file(path)
    if got != want:
        path.unlink()   # a .part resumed from another upload, or the URL now serves another file: start clean next run
        sys.exit(f'{path}: sha256 {got}, pinned {want}; deleted, run again to download it anew')
    return path


def unpack(name, member_filter=None):
    """Extract a pinned archive into toolchain/release-work/<name> (once) and return that directory."""
    dest = WORK / name
    stamp = dest / '.unpacked'
    if stamp.is_file():
        return dest
    shutil.rmtree(dest, ignore_errors=True)
    dest.mkdir(parents=True)
    path = fetch(name)
    if path.suffix == '.zip':
        with zipfile.ZipFile(path) as z:
            z.extractall(dest)
    else:
        with tarfile.open(path) as t:
            t.extractall(dest, filter='data')
    stamp.write_text('')
    return dest


def copy_tree(src, dst, skip=lambda rel: False):
    """Copy src into dst file by file (sorted), leaving out what skip(relative posix path) names."""
    for p in sorted(src.rglob('*')):
        rel = p.relative_to(src)
        if p.is_dir() or skip(rel.as_posix()):
            continue
        (dst / rel).parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(p, dst / rel)


def clean_env(*path_dirs):
    """A process environment without MSYS2 and the user's tools: the Windows system directory and path_dirs only."""
    system = os.environ.get('SystemRoot', r'C:\Windows')
    keep = ('SYSTEMROOT', 'SYSTEMDRIVE', 'TEMP', 'TMP', 'USERPROFILE', 'LOCALAPPDATA', 'APPDATA', 'COMSPEC', 'PATHEXT',
            'NUMBER_OF_PROCESSORS')   # os.environ keys are upper case on Windows
    env = {k: v for k, v in os.environ.items() if k.upper() in keep}
    env['PATH'] = os.pathsep.join([*(str(Path(d)) for d in path_dirs), rf'{system}\System32', system])
    return env


def rust_env(env):
    """env with the Rust compiler reachable: the folder rustc is in, and rustup's and cargo's homes where they are set."""
    found = shutil.which('rustc')
    if not found:
        sys.exit(f'--rust: no rustc on PATH: install rustup (https://rustup.rs); it fetches Rust {build_rust.pinned()} itself')
    homes = {k: os.environ[k] for k in ('RUSTUP_HOME', 'CARGO_HOME') if k in os.environ}
    return {**env, **homes, 'PATH': env['PATH'] + os.pathsep + str(Path(found).parent)}


def run(cmd, **kw):
    print('+', ' '.join(str(c) for c in cmd), flush=True)
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def mib(n):
    return f'{n / (1 << 20):.1f} MiB'


def dir_size(p):
    return sum(f.stat().st_size for f in Path(p).rglob('*') if f.is_file())


# ---- python/ -------------------------------------------------------------------------------------------------------

SEVEN_ZIP = Path(os.environ.get('SEVEN_ZIP', r'C:\Program Files\7-Zip\7z.exe'))


def msi_tables(stream_dir):
    """The tables of an MSI whose streams 7-Zip extracted into stream_dir: {table name: [row dict, ...]}.
    Table streams are named '!<table>' there; strings come from the !_StringPool / !_StringData pair; each
    table stores its columns one after another (column-major), and !_Columns gives their order and types."""
    stream_dir = Path(stream_dir)
    pool = (stream_dir / '!_StringPool').read_bytes()
    text = (stream_dir / '!_StringData').read_bytes()
    strings = [b'']
    pos = 0
    for p in range(4, len(pool) - 3, 4):   # 4 bytes of codepage header, then (size, refcount) per string
        size = struct.unpack_from('<H', pool, p)[0]
        strings.append(text[pos:pos + size].decode('cp1252', 'replace'))
        pos += size
    cols = (stream_dir / '!_Columns').read_bytes()
    n = len(cols) // 8
    columns = {}
    for i in range(n):
        table = strings[struct.unpack_from('<H', cols, 2 * i)[0]]
        number = struct.unpack_from('<H', cols, 2 * n + 2 * i)[0] & 0x7FFF
        name = strings[struct.unpack_from('<H', cols, 4 * n + 2 * i)[0]]
        kind = struct.unpack_from('<H', cols, 6 * n + 2 * i)[0]
        columns.setdefault(table, []).append((number, name, kind))
    tables = {}
    for table, defs in columns.items():
        defs.sort()
        width = [2 if kind & 0x0800 else kind & 0xFF for _, _, kind in defs]   # string refs are 2 bytes here
        raw = (stream_dir / ('!' + table)).read_bytes()
        count = len(raw) // sum(width)
        rows = [dict() for _ in range(count)]
        off = 0
        for (_, name, kind), w in zip(defs, width):
            for r in range(count):
                chunk = raw[off + r * w: off + (r + 1) * w]
                if kind & 0x0800:
                    rows[r][name] = strings[struct.unpack('<H', chunk)[0]]
                else:
                    rows[r][name] = int.from_bytes(chunk, 'little')
            off += w * count
        tables[table] = rows
    return tables


def msi_admin_image(msi, dest):
    """What msiexec /a writes, without msiexec: every file of the MSI at the path its File, Component and Directory
    rows give, under dest. The MSI's streams come from 7-Zip (it names the encoded table streams), its CAB is
    expanded with expand.exe, and nothing opens a window."""
    msi, dest = Path(msi), Path(dest)
    if not SEVEN_ZIP.is_file():
        sys.exit(f'{SEVEN_ZIP}: 7-Zip is needed to read the Tcl/Tk MSI (set SEVEN_ZIP to its 7z.exe)')
    streams = Path(tempfile.mkdtemp(prefix='msi-streams-', dir=WORK))
    try:
        run([SEVEN_ZIP, 'x', '-y', msi, f'-o{streams}'], stdout=subprocess.DEVNULL)
        t = msi_tables(streams)
        directories = {r['Directory']: r for r in t['Directory']}
        components = {r['Component']: r['Directory_'] for r in t['Component']}
        media = t['Media']
        if len(media) != 1:
            sys.exit(f'{msi}: expected one CAB, found {len(media)}')
        cab = streams / media[0]['Cabinet'].lstrip('#')
        cab_dir = streams / 'cab'
        # the Windows expand.exe by full path: a bare 'expand' on PATH can be Git's tab expander
        expand = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32' / 'expand.exe'
        cab_dir.mkdir(parents=True)
        run([expand, '-F:*', cab, cab_dir], stdout=subprocess.DEVNULL)

        def long_name(v):
            return v.split('|', 1)[1] if '|' in v else v

        def folder(key):
            parts = []
            seen = set()
            while key in directories and key not in seen and key != 'TARGETDIR':
                seen.add(key)
                name = long_name(directories[key]['DefaultDir']).rstrip('.')
                if name:
                    parts.append(name)
                key = directories[key]['Directory_Parent']
            return Path(*reversed(parts))

        for f in t['File']:
            src = cab_dir / f['File']
            if not src.is_file():
                sys.exit(f'{msi}: file {f["File"]} is not in its CAB')
            target = dest / folder(components[f['Component_']]) / long_name(f['FileName'])
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(src, target)
    finally:
        shutil.rmtree(streams, ignore_errors=True)


def tcltk_files():
    """Directory holding the python.org installer's tcltk payload, unpacked (not installed) into toolchain/release-work."""
    dest = WORK / 'tcltk'
    if (dest / 'DLLs' / '_tkinter.pyd').is_file():
        return dest
    exe = fetch('python-installer')
    data = exe.read_bytes()
    cabs = []
    pos = data.find(b'MSCF\0\0\0\0')
    while pos >= 0:
        cabs.append((struct.unpack_from('<I', data, pos + 8)[0], pos))
        pos = data.find(b'MSCF\0\0\0\0', pos + 1)
    size, pos = max(cabs)   # the attached container holds all component MSIs
    shutil.rmtree(WORK / 'tcltk-src', ignore_errors=True)
    src = WORK / 'tcltk-src'
    src.mkdir(parents=True)
    (src / 'container.cab').write_bytes(data[pos:pos + size])
    name, want = TCLTK_PAYLOAD
    expand = Path(os.environ.get('SystemRoot', r'C:\Windows')) / 'System32' / 'expand.exe'
    run([expand, '-F:' + name, src / 'container.cab', src], stdout=subprocess.DEVNULL)
    got = sha256_file(src / name)
    if got != want:
        sys.exit(f'{src / name}: sha256 {got}, pinned {want} (not the tcltk component of python 3.14.9)')
    msi = src / (name + '.msi')
    (src / name).rename(msi)
    shutil.rmtree(dest, ignore_errors=True)
    msi_admin_image(msi, dest)
    if not (dest / 'DLLs' / '_tkinter.pyd').is_file():
        sys.exit(f'{dest}: no _tkinter.pyd after msiexec /a')
    return dest


def build_python(out):
    py = out / 'python'
    with zipfile.ZipFile(fetch('python-embed')) as z:
        z.extractall(py)
    (py / 'python314._pth').write_text('python314.zip\n.\nLib/site-packages\n..\n../tools\n../recomp\n', encoding='utf-8')
    # The embeddable Python ignores the script directory and PYTHONPATH once a ._pth file exists, so the folder's own code
    # (installer/, and tools/*.py and recomp/*.py importing their siblings) has to be on the list.
    env = dict(os.environ, UV_CACHE_DIR=str(MAIN_ROOT / 'toolchain' / 'uv-cache'))
    run(['uv', 'pip', 'install', '--target', py / 'Lib' / 'site-packages', '--python', sys.executable,
         '--python-platform', 'windows', '--python-version', '3.14', '--only-binary', ':all:',
         '-r', ROOT / 'tools' / 'requirements-installer.txt'], env=env)
    shutil.rmtree(py / 'Lib' / 'site-packages' / 'bin', ignore_errors=True)   # numpy/cffi console scripts
    tk = tcltk_files()
    for dll in ('_tkinter.pyd', 'tcl90.dll', 'tcl9tk90.dll', 'zlib1.dll'):
        shutil.copy2(tk / 'DLLs' / dll, py / dll)
    copy_tree(tk / 'Lib' / 'tkinter', py / 'tkinter', lambda r: r.startswith('__pycache__'))
    copy_tree(tk / 'tcl', py / 'tcl', lambda r: r.endswith(('.lib', '.sh')) or r.startswith('nmake'))
    check = subprocess.run([str(py / 'python.exe'), '-I', '-c',
                            'import tkinter, numpy, lz4.block, cryptography, cffi, pycparser, fontTools.ttLib, PIL; '
                            'print("python ok: Tcl", tkinter.Tcl().eval("info patchlevel"), "numpy", numpy.__version__)'],
                           env=clean_env(py), capture_output=True, text=True)
    if check.returncode:
        sys.exit('bundled python check failed:\n' + check.stderr)
    print(check.stdout.strip())


# ---- llvm/ ---------------------------------------------------------------------------------------------------------

def build_llvm(out):
    src = unpack('llvm-mingw') / f'llvm-mingw-{LLVM_VERSION}-ucrt-x86_64'
    dst = out / 'llvm'

    def skip(rel):
        top = rel.split('/')[0]
        if top in LLVM_SKIP_DIRS:
            return True
        if top == 'bin':
            return rel not in {f'bin/{n}' for n in LLVM_BIN}
        if top == 'lib':   # lib/clang/<major>/include and the x86_64 Windows builtins; no sanitizers, no other targets
            if rel.startswith('lib/clang/') and '/include/' in rel:
                return False
            return not rel.endswith('/lib/windows/libclang_rt.builtins-x86_64.a')
        return Path(rel).suffix.lower() in LLVM_SKIP_SUFFIXES or rel.startswith('include/ddk/')

    copy_tree(src, dst, skip)
    return dst


# ---- bin/ and deps ---------------------------------------------------------------------------------------------------

def check_translator():
    """Stop on a translator older than the sources. build/xlate is built by hand and only copied here (the Linux release
    builds its own), so without a rebuild a translator change reaches no Windows release, and nothing fails: the runtime
    sends job fields the old exe ignores, as happened to gather_bias."""
    idf = XLATE_DIR / 'totk_xlate.id'
    have = idf.read_text(encoding='ascii').strip() if idf.is_file() else 'none'
    want = build_xlate.identity()
    if have != want:
        sys.exit(f'build/xlate has translator {have[:16]}, the sources are {want[:16]}: run tools/build_xlate.py')


def build_bin(out):
    b = out / 'bin'
    b.mkdir(parents=True, exist_ok=True)
    for f in ('totk_xlate.exe', 'totk_xlate.id'):
        shutil.copy2(XLATE_DIR / f, b / f)
    shutil.copy2(MAIN_ROOT / 'toolchain' / 'hactool' / 'hactool.exe', b / 'hactool.exe')
    dll = unpack('sdl3-dll') / 'SDL3.dll'
    if sha256_file(dll) != SDL3_DLL_SHA256:
        sys.exit(f'{dll}: not the pinned SDL3.dll')
    shutil.copy2(dll, b / 'SDL3.dll')
    shutil.copy2(unpack('opus') / 'ucrt64' / 'bin' / 'libopus-0.dll', b / 'libopus-0.dll')
    shutil.copy2(unpack('ninja') / 'ninja.exe', b / 'ninja.exe')


def build_deps(out):
    """runtime/deps: the headers and import libraries build_game.py --deps expects (include/, lib/)."""
    d = out / 'runtime' / 'deps'
    (d / 'include').mkdir(parents=True, exist_ok=True)
    (d / 'lib').mkdir(parents=True, exist_ok=True)
    sdl = unpack('sdl3-devel') / f'SDL3-{SDL_VERSION}' / 'x86_64-w64-mingw32'
    copy_tree(sdl / 'include', d / 'include')
    shutil.copy2(sdl / 'lib' / 'libSDL3.dll.a', d / 'lib')
    for pkg, dirs, libs in (('opus', ['opus'], ['libopus.dll.a']), ('libvpx', ['vpx'], ['libvpx.a']),
                            ('vulkan-headers', ['vulkan', 'vk_video'], []), ('vulkan-loader', [], ['libvulkan-1.dll.a']),
                            ('vma', ['vma'], [])):
        root = unpack(pkg) / 'ucrt64'
        for inc in dirs:
            copy_tree(root / 'include' / inc, d / 'include' / inc)
        for lib in libs:
            shutil.copy2(root / 'lib' / lib, d / 'lib')
    zstd = unpack('zstd') / 'ucrt64'
    for name in ('zstd.h', 'zstd_errors.h'):
        shutil.copy2(zstd / 'include' / name, d / 'include')
    shutil.copy2(zstd / 'lib' / 'libzstd.a', d / 'lib')


# Licence texts kept in this repository: (path, name in licenses/).
REPO_LICENSES = [
    ('LICENSE', 'LumenRecast-LICENSE.txt'),   # this project and totk-pc-recomp, its base
    ('tools/vendor/ryujinx/LICENSE.txt', 'Ryujinx-LICENSE.txt'),
    ('tools/vendor/ryujinx/src/Spv.Generator/LICENSE', 'Spv.Generator-LICENSE.txt'),
    ('tools/xlate/LICENSE', 'totk_xlate-LICENSE.txt'),
    # NativeAOT links the .NET runtime into totk_xlate.exe; both files are from the NuGet package
    # microsoft.netcore.app.runtime.nativeaot.win-x64 10.0.15
    ('tools/xlate/dotnet/LICENSE.TXT', 'dotnet-LICENSE.txt'),
    ('tools/xlate/dotnet/THIRD-PARTY-NOTICES.TXT', 'dotnet-THIRD-PARTY-NOTICES.txt'),
    ('tools/hactool/THIRD-PARTY-LICENSES.txt', 'hactool-THIRD-PARTY-LICENSES.txt'),   # mbed TLS, cJSON, LZ4, ConvertUTF
    ('tools/hactool/Apache-2.0.txt', 'Apache-2.0.txt'),   # mbed TLS, OpenSSL, Vulkan-Headers
    ('runtime/third_party/imgui/LICENSE.txt', 'DearImGui-LICENSE.txt'),
    ('runtime/third_party/FidelityFX/LICENSE.txt', 'FidelityFX-SDK-LICENSE.txt'),
    ('runtime/third_party/streamline/LICENSE.txt', 'NVIDIA-Streamline-LICENSE.txt'),   # headers only
    ('runtime/shaders/ffx/LICENSE.txt', 'FidelityFX-FSR-LICENSE.txt'),
    ('runtime/ui/fonts/LICENSE-Roboto.txt', 'Roboto-LICENSE.txt'),
]
# Every program and library in bin/ and the texts it needs in licenses/. check_licenses stops on a file not listed here.
BIN_LICENSES = {
    'totk_xlate.exe': ['totk_xlate-LICENSE.txt', 'Ryujinx-LICENSE.txt', 'Spv.Generator-LICENSE.txt', 'dotnet-LICENSE.txt',
                       'dotnet-THIRD-PARTY-NOTICES.txt'],
    'hactool.exe': ['hactool-LICENSE.txt', 'hactool-THIRD-PARTY-LICENSES.txt', 'Apache-2.0.txt'],
    'SDL3.dll': ['SDL3-LICENSE.txt'],
    'libopus-0.dll': ['opus-COPYING.txt'],
    'ninja.exe': ['ninja-COPYING.txt'],
}
# The same for the folders of runtime/third_party/.
THIRD_PARTY_LICENSES = {
    'imgui': ['DearImGui-LICENSE.txt'],
    'FidelityFX': ['FidelityFX-SDK-LICENSE.txt'],
    'streamline': ['NVIDIA-Streamline-LICENSE.txt'],
}
# Texts of what is compiled into libtotkrt.a and LumenRecast.exe or lies in runtime/deps, and the project's own.
OTHER_LICENSES = ['LumenRecast-LICENSE.txt', 'FidelityFX-FSR-LICENSE.txt', 'Roboto-LICENSE.txt', 'MacNativeGames-LICENSE.txt',
                  'vulkan-headers-LICENSE.txt', 'vulkan-loader-LICENSE.txt', 'vulkan-memory-allocator-LICENSE.txt',
                  'zstd-LICENSE.txt', 'libvpx-LICENSE.txt', 'libvpx-PATENTS.txt', 'llvm-mingw-LICENSE.txt',
                  'Tcl-Tk-license.terms']
# With --rust the Rust standard library is in LumenRecast.exe and libtotkrt.a's companion: the compiler's
# share/doc/rust/<path> -> name in licenses/. The copyright list holds the notices of the crates the library uses.
RUST_LICENSES = {'COPYRIGHT-library.html': 'Rust-std-COPYRIGHT.html', 'licenses/MIT.txt': 'Rust-MIT.txt',
                 'licenses/Apache-2.0.txt': 'Rust-Apache-2.0.txt', 'licenses/LLVM-exception.txt': 'Rust-LLVM-exception.txt',
                 'licenses/Unicode-3.0.txt': 'Rust-Unicode-3.0.txt'}
# Texts that stay in their component's own folder.
IN_PLACE_LICENSES = ['LICENSE', 'THIRD_PARTY_NOTICES.md', 'llvm/LICENSE.TXT', 'python/LICENSE.txt',
                     'python/tcl/tk9.0/demos/license.terms',   # Tcl/Tk: the only copy the python.org component carries
                     *(f'llvm/x86_64-w64-mingw32/share/mingw32/{n}' for n in (
                         'COPYING', 'COPYING.MinGW-w64.txt', 'COPYING.MinGW-w64-runtime.txt', 'COPYING.winpthreads.txt')),
                     'tools/vendor/macnativegames/LICENSE',
                     'ru-patcher/data/cyr/LICENSE-Roboto-Condensed.txt',
                     'ru-patcher/data/fonts-skel/LICENSE-Roboto-Condensed.txt']
# Never in a release (THIRD_PARTY_NOTICES.md, "Not in this repository, and why"); lower case, fnmatch patterns.
NOT_SHIPPED = ['ooz*.pyd', 'ooz*.dll', 'ooz*.so', 'nvngx*.dll', 'sl.*.dll', 'sl_nvperf.*', 'ultrawide_layout.py']


def collect_licenses(out):
    lic = out / 'licenses'
    lic.mkdir(parents=True, exist_ok=True)
    pairs = [(ROOT / path, name) for path, name in REPO_LICENSES] + [
        (unpack('opus') / 'ucrt64' / 'share' / 'licenses' / 'opus' / 'COPYING', 'opus-COPYING.txt'),
        (unpack('vulkan-headers') / 'ucrt64' / 'share' / 'licenses' / 'vulkan-headers' / 'LICENSE', 'vulkan-headers-LICENSE.txt'),
        (unpack('vulkan-loader') / 'ucrt64' / 'share' / 'licenses' / 'vulkan-loader' / 'LICENSE', 'vulkan-loader-LICENSE.txt'),
        (unpack('vma') / 'ucrt64' / 'share' / 'licenses' / 'VulkanMemoryAllocator' / 'LICENSE', 'vulkan-memory-allocator-LICENSE.txt'),
        (unpack('sdl3-dll') / 'LICENSE.txt', 'SDL3-LICENSE.txt'),
        (unpack('zstd') / 'ucrt64' / 'share' / 'licenses' / 'zstd' / 'LICENSE', 'zstd-LICENSE.txt'),
        (MAIN_ROOT / 'toolchain' / 'hactool' / 'LICENSE', 'hactool-LICENSE.txt'),
        (MAIN_ROOT / 'refs' / 'MacNativeGames' / 'LICENSE', 'MacNativeGames-LICENSE.txt'),
    ]
    for src, name in pairs:
        shutil.copy2(src, lic / name)
    with tarfile.open(fetch('ninja-src')) as t:   # ninja-win.zip holds only the program
        (lic / 'ninja-COPYING.txt').write_bytes(t.extractfile('ninja-1.13.2/COPYING').read())
    with tarfile.open(fetch('libvpx-src')) as t:   # the MSYS2 package carries no licence text; the notice needs both
        for member, name in (('libvpx-1.17.0/LICENSE', 'libvpx-LICENSE.txt'), ('libvpx-1.17.0/PATENTS', 'libvpx-PATENTS.txt')):
            (lic / name).write_bytes(t.extractfile(member).read())
    shutil.copy2(out / 'llvm' / 'LICENSE.TXT', lic / 'llvm-mingw-LICENSE.txt')
    shutil.copy2(out / 'python' / 'tcl' / 'tk9.0' / 'demos' / 'license.terms', lic / 'Tcl-Tk-license.terms')


def collect_rust_licenses(out):
    """The Rust standard library is linked into LumenRecast.exe and lumen.exe: its copyright list and licence texts, as
    the compiler's own documentation carries them. license_problems asks for them when runtime/ holds liblumen_rt.a."""
    docs = build_rust.sysroot() / 'share' / 'doc' / 'rust'
    for path, name in RUST_LICENSES.items():
        if not (docs / path).is_file():
            sys.exit(f'{docs / path} not found: the rustc component of the pinned toolchain carries it')
        shutil.copy2(docs / path, out / 'licenses' / name)


def license_problems(out):
    """What keeps the folder from being released: a missing or blank licence text, a component without one, a file that
    must not be shipped."""
    problems = []

    def need(rel, why):
        p = out / rel
        if not p.is_file():
            problems.append(f'{rel}: missing ({why})')
        elif not p.read_bytes().strip():
            problems.append(f'{rel}: empty ({why})')

    for rel in IN_PLACE_LICENSES:
        need(rel, 'every release')
    for name in OTHER_LICENSES:
        need(f'licenses/{name}', 'every release')
    if (out / 'runtime' / build_rust.RT_LIB).is_file():
        for name in RUST_LICENSES.values():
            need(f'licenses/{name}', f'runtime/{build_rust.RT_LIB}')
    for folder, table, what in (('bin', BIN_LICENSES, 'BIN_LICENSES'),
                                ('runtime/third_party', THIRD_PARTY_LICENSES, 'THIRD_PARTY_LICENSES')):
        for p in sorted((out / folder).glob('*')):
            if p.name in table:
                for name in table[p.name]:
                    need(f'licenses/{name}', f'{folder}/{p.name}')
            elif p.is_dir() or p.suffix.lower() in ('.exe', '.dll'):
                problems.append(f'{folder}/{p.name}: no licence listed in {what}')
    # a wheel names its licence files in METADATA, relative to <dist-info>/licenses
    dists = sorted((out / 'python' / 'Lib' / 'site-packages').glob('*.dist-info'))
    if not dists:
        problems.append('python/Lib/site-packages: no installed packages found')
    for dist in dists:
        rel = dist.relative_to(out).as_posix()
        meta = dist / 'METADATA'
        head = meta.read_text(encoding='utf-8').split('\n\n')[0] if meta.is_file() else ''
        names = [line.split(':', 1)[1].strip() for line in head.splitlines() if line.startswith('License-File:')]
        if not names:
            problems.append(f'{rel}: names no licence file')
        for name in names:
            need(f'{rel}/licenses/{name}', dist.name)
    for p in sorted(out.rglob('*')):
        if any(fnmatch.fnmatchcase(p.name.lower(), pattern) for pattern in NOT_SHIPPED):
            problems.append(f'{p.relative_to(out).as_posix()}: must not be in a release')
    return problems


def check_licenses(out):
    problems = license_problems(out)
    if problems:
        sys.exit('licence check: the release is not complete:\n  ' + '\n  '.join(problems))
    print(f'licence check: {sum(1 for _ in (out / "licenses").iterdir())} texts in licenses/, no gap')


# ---- runtime/, recomp/, tools/, data/ ---------------------------------------------------------------------------------

def gen_dir(version):
    """generated C of one game version: MAKE_RELEASE_GEN names the folder (a patched lift, e.g. generated/v202-fps60),
    else generated/<version> under MAIN_ROOT."""
    return Path(os.environ['MAKE_RELEASE_GEN']).resolve() if os.environ.get('MAKE_RELEASE_GEN') else MAIN_ROOT / 'generated' / version


def lifted_version():
    """The game version whose generated C the runtime library and --prove build against: v121, else v143."""
    for version in ('v202', 'v121', 'v143'):   # v202 is Z-A 2.0.2; v121 and v143 are TotK
        if (MAIN_ROOT / 'generated' / version / 'layout.json').is_file():
            return version
    sys.exit('neither generated/v121 nor generated/v143 exists: extract a game version and lift it first '
             '(tools/extract.py, recomp/gen.py; docs/building.md)')


def profiles():
    """{version tag: .profdata} of build/pgo (tools/pgo.py merge). A profile trained on another recomp/ than the one
    shipped still works but misses the functions whose generated C changed since: warn, so the next release retrains."""
    tree = subprocess.run(['git', '-C', str(ROOT), 'rev-parse', 'HEAD:recomp'], capture_output=True, text=True).stdout.strip()
    dirty = subprocess.run(['git', '-C', str(ROOT), 'status', '--porcelain', '--', 'recomp'], capture_output=True,
                           text=True).stdout.strip()
    found = {}
    for p in sorted(PGO_DIR.glob('pgo-*.profdata')):
        rec = p.with_suffix('.json')
        record = json.loads(rec.read_text(encoding='utf-8')) if rec.is_file() else {}
        if record.get('recomp_tree') != tree or dirty:
            print(f'make_release: warning: {p.name} was trained on recomp tree {record.get("recomp_tree", "unknown")[:12]}, '
                  f'this is {tree[:12]}{" with local changes" if dirty else ""}: functions whose generated C changed '
                  'build without a profile; retrain (docs/building.md, "Profile-guided build")', file=sys.stderr)
        found[p.stem.removeprefix('pgo-')] = p
    if not found:
        print(f'make_release: no execution profile in {PGO_DIR}: installs build the game at -O1', file=sys.stderr)
    return found


def runtime_lib(out, llvm, pgo, rust=False):
    """Build libtotkrt.a (x86-64-v3) and libtotkrt-v2.a (x86-64-v2) with the folder's llvm/, and copy them, the headers
    and the install-side sources into runtime/. pgo: profiles() of the release. rust: liblumen_rt.a beside them answers
    for part of the runtime (build_game.py --rust); one file serves both libraries, since Rust code is built for plain
    x86-64 and looks at the CPU at run time."""
    version = lifted_version()
    gen = gen_dir(version)
    rt = out / 'runtime'
    # the runtime is the same for every update: any update's profile covers it (the newest update's, as players run it)
    newest = sorted(pgo.items())[-1:]
    env = clean_env(llvm / 'bin', out / 'bin')
    for cpu, name in (('v3', 'libtotkrt.a'), ('v2', 'libtotkrt-v2.a')):
        build = MAIN_ROOT / 'build' / 'release-check' / f'rtlib-{cpu}'
        run([sys.executable, ROOT / 'tools' / 'build_game.py', '--game', GAME, '--make-runtime-lib', '--toolchain', llvm, '--cpu', cpu,
             '--version', version, '--deps', out / 'runtime' / 'deps', '--ninja', out / 'bin' / 'ninja.exe',
             '--gen', gen, '--out', build, *(['--pgo', newest[0][1]] if newest else []),
             *(['--expected', EXPECTED] if EXPECTED else []), *(['--rust'] if rust else [])],
            env=rust_env(env) if rust else env)
        shutil.copy2(build / 'libtotkrt.a', rt / name)
        if rust:
            shutil.copy2(build / build_rust.RT_LIB, rt / build_rust.RT_LIB)
    for p in sorted((ROOT / 'runtime').rglob('*')):
        if p.suffix in RUNTIME_SUFFIXES and p.is_file():
            (rt / p.relative_to(ROOT / 'runtime')).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(p, rt / p.relative_to(ROOT / 'runtime'))
    for name in sorted(build_game.INSTALL_SIDE):   # compiled at install, so left out of libtotkrt.a
        shutil.copy2(ROOT / 'runtime' / name, rt / name)


def build_sources(out, pgo):
    copy_tree(ROOT / 'recomp', out / 'recomp', lambda r: not r.endswith(('.py', '.txt')) or '__pycache__' in r)
    for f in TOOLS_FILES + ZA_TOOLS_FILES:
        (out / 'tools').mkdir(exist_ok=True)
        shutil.copy2(ROOT / 'tools' / f, out / 'tools' / f)
    for d in TOOLS_DIRS:
        copy_tree(ROOT / 'tools' / d, out / 'tools' / d, lambda r: '__pycache__' in r or r.endswith('.md'))
    # Z-A's game profile (games/za: ids, the 2.0.2 build id, the expected module hashes) for build_game and the lift
    copy_tree(ROOT / 'games', out / 'games', lambda r: '__pycache__' in r)
    # Z-A's first-start shader preparation: the script, the shader list
    # and the starter pipeline keys. prepare_za.py copies them next to lumen.exe.
    (out / 'shader-prep').mkdir(exist_ok=True)
    for f in SHADER_PREP_FILES:
        src = ROOT / 'shader-prep' / f
        if not src.is_file():
            raise SystemExit(f'{src} is missing')
        shutil.copy2(src, out / 'shader-prep' / f)
    (out / 'data').mkdir(exist_ok=True)
    if GAME == 'za':
        # The MacNativeGames list is TotK's. Z-A's shader warm-up is its own first-run step (shader-list-src,
        # za_shader_list.py), so the release carries an empty list: only this comment, no variants. The installer's
        # layout still expects the file.
        text = '# Pokemon Legends: Z-A: no shader list here; the first-run warm-up builds its own (shader-list-src).\n'
    else:
        text = shader_list.history(MAIN_ROOT / 'refs' / 'MacNativeGames', MNG_COMMIT)
    (out / 'data' / 'shader_list.tsv').write_text(text, encoding='utf-8', newline='\n')
    for p in pgo.values():
        for f in (p, p.with_suffix('.json')):
            if f.is_file():
                shutil.copy2(f, out / 'data' / f.name)
    copy_tree(ROOT / 'installer', out / 'installer', lambda r: '__pycache__' in r)
    # the settings a problem report may quote: known[] of runtime/cfg.c (installer/report_collect.py)
    shutil.copy2(ROOT / 'runtime' / 'cfg.c', out / 'installer' / 'config-keys.txt')
    copy_tree(ROOT / 'updater', out / 'updater', lambda r: '__pycache__' in r)   # docs/updater.md
    shutil.copy2(ROOT / 'lumen.ini.example', out / 'lumen.ini.example')
    # the Russian patcher: builds the mod on the player's PC from the player's own RomFS (nothing of the game is shipped)
    copy_tree(ROOT / 'ru-patcher', out / 'ru-patcher', lambda r: '__pycache__' in r)
    shutil.copy2(ROOT / 'THIRD_PARTY_NOTICES.md', out / 'THIRD_PARTY_NOTICES.md')
    shutil.copy2(ROOT / 'LICENSE', out / 'LICENSE')
    (out / 'VERSION').write_text(version() + '\n', encoding='utf-8')


def version():
    """The port version from VERSION with the commit as build metadata: 0.1.0+973c626. The commit keeps two releases of
    one version apart, so the installer reruns the steps an earlier release made."""
    r = subprocess.run(['git', '-C', ROOT, 'rev-parse', '--short', 'HEAD'], capture_output=True, text=True)
    if r.returncode or not r.stdout.strip():
        sys.exit('no git version: not a git checkout')
    return (ROOT / 'VERSION').read_text(encoding='utf-8').strip() + '+' + r.stdout.strip()


def build_lumen(out, llvm, rust=False):
    """LumenRecast.exe, the Lumen Recast launcher (launcher-lumen/: ImGui over DirectX 11). Built the way
    launcher-lumen's build.sh does, with the bundled llvm-mingw. Its --prepare mode runs python\\python.exe
    installer\\prepare_za.py with the same arguments (RecompLauncher's prepare step). rust: the archive, mod and save code comes
    from rust/ through launcher-lumen/rust/ instead of the C++ files of build_rust.LAUNCHER_SOURCES."""
    src = ROOT / 'launcher-lumen'
    imgui = src / 'third_party' / 'imgui'
    work = MAIN_ROOT / 'build' / 'release-check' / 'lumen'
    work.mkdir(parents=True, exist_ok=True)
    env = clean_env(llvm / 'bin')
    cxx = llvm / 'bin' / 'x86_64-w64-mingw32-clang++.exe'
    if not cxx.is_file():
        sys.exit(f'{cxx}: no MinGW C++ compiler in the bundled llvm-mingw')
    # SDL3's headers only: the Controls page loads SDL3.dll at run time (pad_capture.cpp), the launcher starts without it
    sdl = unpack('sdl3-devel') / f'SDL3-{SDL_VERSION}' / 'x86_64-w64-mingw32'
    flags = ['-O2', '-std=c++17', '-Wall', '-Wno-unused-function', f'-I{src}', f'-I{imgui}', f'-I{ROOT / "runtime"}',
             f'-I{sdl / "include"}', '-DUNICODE', '-D_UNICODE']
    prefix_map = f'-ffile-prefix-map={ROOT}=lumen'   # __FILE__ of the asserts must not name the builder's folders
    flags.append(prefix_map)
    objects = []

    def compile_one(source, name, extra=()):
        if rust and source.is_relative_to(src) and source.relative_to(src).as_posix() in build_rust.LAUNCHER_SOURCES:
            return
        obj = work / (name + '.o')
        run([cxx, *flags, *extra, '-c', source, '-o', obj], env=env)
        objects.append(obj)

    for f in ('imgui', 'imgui_draw', 'imgui_tables', 'imgui_widgets'):
        compile_one(imgui / f'{f}.cpp', f, ('-w',))
    for f in ('imgui_impl_win32', 'imgui_impl_dx11'):
        compile_one(imgui / 'backends' / f'{f}.cpp', f, ('-w',))
    compile_one(src / 'ini.cpp', 'ini')
    compile_one(src / 'slots' / 'slots.cpp', 'slots')
    compile_one(src / 'slots' / 'save_importer.cpp', 'save_importer')
    compile_one(src / 'slots' / 'za_check.cpp', 'za_check')
    compile_one(src / 'slots' / 'save_fs.cpp', 'save_fs')
    compile_one(src / 'slots' / 'save_tx.cpp', 'save_tx')
    compile_one(src / 'slots' / 'zip.cpp', 'zip')
    compile_one(src / 'slots' / 'auto_res.cpp', 'auto_res')
    compile_one(src / 'mods' / 'mod_zip.cpp', 'mod_zip')
    compile_one(src / 'mods' / 'mod_install.cpp', 'mod_install')
    compile_one(src / 'report.cpp', 'report')
    # the private report minidump, shared with the game's own crash dump (runtime/platform/minidump_privacy_win.c): C
    cc = llvm / 'bin' / 'x86_64-w64-mingw32-clang.exe'
    obj = work / 'minidump_privacy_win.o'
    run([cc, '-O2', '-std=c11', '-Wall', prefix_map, '-DUNICODE', '-D_UNICODE', '-c',
         ROOT / 'runtime' / 'platform' / 'minidump_privacy_win.c', '-o', obj], env=env)
    objects.append(obj)
    compile_one(src / 'input_bindings.cpp', 'input_bindings')
    compile_one(src / 'pad_capture.cpp', 'pad_capture')
    # the game's binding tables and rules (C): the Controls page writes what the game's F1 menu would
    cc = llvm / 'bin' / 'x86_64-w64-mingw32-clang.exe'
    libs = []
    if rust:
        for f in build_rust.LAUNCHER_BRIDGES:
            compile_one(src / f, Path(f).stem, (f'-I{ROOT / "rust" / "include"}',))
        target = build_rust.WINDOWS
        libs = [build_rust.build(work / 'rust', target) / build_rust.LAUNCHER_LIB, *build_rust.LINK_LIBS[target]]
    else:
        run([cc, '-O2', '-Wall', prefix_map, f'-I{ROOT / "runtime"}', '-c', ROOT / 'runtime' / 'input_map.c', '-o', work / 'input_map.o'],
            env=env)
        objects.append(work / 'input_map.o')
    compile_one(src / 'launcher.cpp', 'launcher')
    res = work / 'launcher_lumen_rc.o'   # the icon of LumenRecast.exe
    run([llvm / 'bin' / 'llvm-windres.exe', '-I', ROOT / 'runtime', '-O', 'coff', src / 'launcher.rc', '-o', res], env=env)
    run([cxx, '-municode', '-mwindows', '-static', '-o', out / 'LumenRecast.exe', *objects, res, *libs,
         '-ld3d11', '-ldxgi', '-ld3dcompiler', '-ldwmapi', '-lole32', '-luuid', '-lwindowscodecs', '-lshell32',
         '-lgdi32', '-luser32'], env=env)
    # the start screen picture; without it the launcher shows a placeholder
    shutil.copy2(src / 'assets' / 'launcher-bg.png', out / 'launcher-bg.png')


# ---- checks ----------------------------------------------------------------------------------------------------------

def check_folder(out):
    """check_content over every file of the release folder; a hit stops the build."""
    bad = []
    for p in sorted(out.rglob('*')):
        if p.is_file():
            bad += [f'{p.relative_to(out)}: {problem}' for problem in check_content.problems_for(p, allow_large=True)]
    if bad:
        sys.exit('game-derived content in the release folder:\n' + '\n'.join(bad))
    print(f'check_content: {sum(1 for p in out.rglob("*") if p.is_file())} files, no hit')


ZA_BUNDLE = [
    'LumenRecast.exe', 'python/python.exe', 'VERSION', 'LICENSE', 'THIRD_PARTY_NOTICES.md',
    'licenses/Ryujinx-LICENSE.txt', 'licenses/DearImGui-LICENSE.txt', 'licenses/ninja-COPYING.txt',
    'installer/prepare_za.py', 'installer/za_check.py', 'updater/lumen_updater.py', 'updater/folder_lock.py',
    'tools/build_game.py', 'tools/game_profile.py', 'tools/za_recon.py', 'tools/extract_game_romfs.py', 'tools/extract.py',
    'tools/za_dlc.py', 'tools/make_fallback_fonts.py', 'tools/make_za_icons.py', 'tools/make_za_places.py', 'tools/make_za_far_houses.py', 'tools/za_trpfs.py', 'tools/button_icons.py',
    'tools/ncz.py', 'tools/romfs_index.py', 'tools/vendor/macnativegames/extract_exefs.py',
    'tools/vendor/macnativegames/extract_romfs.py',
    'recomp/gen.py', 'recomp/patches-v202.txt', 'games/za/game.toml', 'games/za/patches-v202.txt',
    'runtime/libtotkrt.a', 'runtime/romfs.c', 'runtime/patches.c',
    'runtime/deps/include/vulkan', 'runtime/deps/lib',
    'bin/hactool.exe', 'bin/ninja.exe', 'bin/SDL3.dll', 'bin/libopus-0.dll', 'bin/totk_xlate.exe',
    'llvm/bin/clang++.exe', 'llvm/bin/ld.lld.exe',
    'shader-prep/prepare_shaders.py', 'shader-prep/za-shader-list.bin', 'shader-prep/pipeline-keys-starter.bin',
]


def check_bundle_za(out):
    """Z-A's bundle: the files installer/prepare_za.py and the game need are in the folder, and the release's python
    imports the prepare modules. The prepare itself (lift, build, warm-up) runs in the release folder: see the run
    below, and the test of --prepare in the thread's notes."""
    missing = [n for n in ZA_BUNDLE if not (out / n).exists()]
    if missing:
        sys.exit('bundle check: missing in the release folder: ' + ', '.join(missing))
    py = out / 'python' / 'python.exe'
    code = ('import sys; sys.path[:0] = ["tools", "installer"]; '
            'import za_recon, extract_game_romfs, build_game, game_profile, za_check, ncz, za_dlc, make_za_icons, make_za_places, make_za_far_houses, za_trpfs; print("imports ok")')
    r = subprocess.run([py, '-c', code], cwd=out, env=clean_env(out / 'python'), capture_output=True, text=True,
                       timeout=300)
    if r.returncode or 'imports ok' not in r.stdout:
        sys.exit(f'bundle check: the release python cannot import the prepare modules (exit {r.returncode})\n'
                 f'{r.stdout[-1500:]}\n{r.stderr[-2500:]}')
    print(f'bundle check: {len(ZA_BUNDLE)} files present, the release python imports the prepare modules')


def sizes(out):
    rows = [(p.name if p.is_dir() else p.name, dir_size(p) if p.is_dir() else p.stat().st_size) for p in sorted(out.iterdir())]
    for name, n in rows:
        print(f'  {name:26} {mib(n):>12}')
    print(f'  {"total":26} {mib(sum(n for _, n in rows)):>12}')


def zip_date():
    """The date of every file in the zip: the commit's. Reproducible like a fixed date, and new with each release:
    Python reuses a compiled .pyc while its source keeps the same date and size, so with one date for all releases a
    release unpacked over an older one could run the older code."""
    r = subprocess.run(['git', '-C', ROOT, 'show', '-s', '--format=%ct', 'HEAD'], capture_output=True, text=True)
    if r.returncode or not r.stdout.strip():
        sys.exit('no git commit date: not a git checkout')
    return time.gmtime(int(r.stdout))[:6]


def write_zip(out, path):
    path.parent.mkdir(parents=True, exist_ok=True)
    date = zip_date()
    with zipfile.ZipFile(path, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for p in sorted(out.rglob('*')):
            if p.is_file() and '__pycache__' not in p.parts:   # check_bundle_za's imports leave them behind
                info = zipfile.ZipInfo((Path(out.name) / p.relative_to(out)).as_posix(), date)
                info.compress_type = zipfile.ZIP_DEFLATED
                info.external_attr = 0o644 << 16
                z.writestr(info, p.read_bytes(), compresslevel=6)
    print(f'{path}: {mib(path.stat().st_size)}')
    # Published beside the zip, in the sha256sum format, so a download can be checked.
    sums = path.with_name(path.name + '.sha256')
    sums.write_text(f'{sha256_file(path)}  {path.name}\n', encoding='utf-8', newline='\n')
    print(f'{sums}: written')


def prove(out, cpu='v3'):
    """Compile the generated C and link lumen.exe with the folder's tools only, then run its self-test."""
    out = out.resolve()
    version = lifted_version()
    gen = gen_dir(version)
    ext = MAIN_ROOT / 'build' / 'extracted' / version
    chk = MAIN_ROOT / 'build' / 'release-check'
    env = clean_env(out / 'python', out / 'llvm' / 'bin', out / 'bin')
    pgo = out / 'data' / f'pgo-{version}.profdata'
    t0 = time.time()
    run([out / 'python' / 'python.exe', out / 'tools' / 'build_game.py', '--game', GAME, '--toolchain', out / 'llvm', '--cpu', cpu,
         '--deps', out / 'runtime' / 'deps', '--runtime', out / 'runtime',
         '--runtime-lib', out / 'runtime' / ('libtotkrt-v2.a' if cpu == 'v2' else 'libtotkrt.a'),
         '--ninja', out / 'bin' / 'ninja.exe', '--version', version, '--gen', gen, '--out', chk, '--exefs', ext / 'exefs',
         '--romfs', ext / 'romfs', '--profile', chk / 'profile', *(['--pgo', pgo] if pgo.is_file() else [])],
        env=env)
    print(f'prove: build {time.time() - t0:.0f} s')
    for dll in ('SDL3.dll', 'libopus-0.dll'):
        shutil.copy2(out / 'bin' / dll, chk / dll)
    r = subprocess.run([str(chk / 'lumen.exe'), '--selftest'], cwd=chk, env=clean_env(chk), capture_output=True,
                       text=True, timeout=900)
    tail = (r.stdout.strip().splitlines() or [''])[-1]
    print(f'--selftest: exit {r.returncode}: {tail}')
    if r.returncode:
        sys.exit('self-test failed')


def sign_update(zip_path, args):
    """update-manifest.json + .sig beside the zip (tools/make_update_manifest.py does the signing and its checks)."""
    import make_update_manifest as mum   # imports cryptography: only when signing
    plain = (ROOT / 'VERSION').read_text(encoding='utf-8').strip()   # the updater compares this part only
    tag = args.release_tag or f'v{plain}'
    if args.release_tag and args.release_tag.lstrip('v').split('-')[0] != plain:
        print(f'make_release: warning: tag {args.release_tag} does not match VERSION {plain}', file=sys.stderr)
    key = mum.load_key(args.sign_key, 'LUMEN_UPDATE_SIGNING_KEY')
    url = f'https://github.com/Wohorchik/lumen-recast/releases/download/{tag}/{zip_path.name}'
    try:
        m = mum.sign_release(zip_path, url, plain, key, zip_path.parent, requires_rebuild=args.requires_rebuild,
                             runtime_abi=args.runtime_abi, shader_cache_schema=args.shader_cache_schema,
                             notes=args.notes)
    except mum.lu.UpdateError as e:
        sys.exit(f'make_release: the updater would reject this manifest: {e}')
    print(f'{zip_path.parent / "update-manifest.json"}: version {plain}, {len(m["files"])} files, signed; '
          f'upload it, its .sig and {zip_path.name} to the release {tag} (not marked pre-release)')


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', type=Path, required=True, help='release folder (replaced)')
    ap.add_argument('--zip', type=Path, help='also write the folder as this zip, with <zip>.sha256 beside it')
    ap.add_argument('--rust', action='store_true',
                    help='build the parts rust/ covers from Rust (rust/README.md); without it the release is C and C++ only')
    ap.add_argument('--prove', action='store_true', help='only run the compile-and-probe check on an existing folder')
    ap.add_argument('--cpu', choices=('v2', 'v3'), default='v3',
                    help='--prove: build and run the check for this CPU level (default v3)')
    sg = ap.add_argument_group('update signing (--sign, needs --zip; docs/updater.md)')
    sg.add_argument('--sign', action='store_true', help='also write the signed update manifest beside the zip')
    sg.add_argument('--sign-key', type=Path,
                    help='private key PEM file (default: the PEM text in the LUMEN_UPDATE_SIGNING_KEY variable)')
    sg.add_argument('--release-tag', help='the GitHub release tag the zip goes to (default: v<VERSION>)')
    sg.add_argument('--requires-rebuild', action='store_true',
                    help='the update changes the runtime or the generated code: the game must be built again')
    sg.add_argument('--runtime-abi', type=int)
    sg.add_argument('--shader-cache-schema', type=int)
    sg.add_argument('--notes', help='release notes shown by the updater')
    args = ap.parse_args()
    if args.sign and not args.zip:
        ap.error('--sign needs --zip')
    if args.sign and not args.sign_key and not os.environ.get('LUMEN_UPDATE_SIGNING_KEY'):
        ap.error('--sign: no key (set LUMEN_UPDATE_SIGNING_KEY or pass --sign-key); checked before the long build')
    out = args.out.resolve()
    if args.prove:
        prove(out, args.cpu)
        return
    check_translator()
    if out.exists():
        shutil.rmtree(out)
    out.mkdir(parents=True)
    build_python(out)
    llvm = build_llvm(out)
    build_bin(out)
    build_deps(out)
    pgo = profiles()
    runtime_lib(out, llvm, pgo, args.rust)
    build_sources(out, pgo)
    build_lumen(out, llvm, args.rust)
    collect_licenses(out)
    if args.rust:
        collect_rust_licenses(out)
    check_licenses(out)
    check_folder(out)
    check_bundle_za(out)
    sizes(out)
    if args.zip:
        write_zip(out, args.zip.resolve())
        if args.sign:
            sign_update(args.zip.resolve(), args)


if __name__ == '__main__':
    main()
