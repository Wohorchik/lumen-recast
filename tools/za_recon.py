"""Stage-0 recon of a Pokemon Legends: Z-A dump: metadata only, safe to paste into a chat.

usage: za_recon.py --base <base.nsz|nsp|xci> --update <update.nsz|nsp> --keys <prod.keys> --work <dir> --out <report.json>
       za_recon.py --exefs <extracted ExeFS dir> --out <report.json>

Pipeline: unpack an NSZ/XCZ into --work (tools/ncz.py, needs Python 3.14: run under .venv-py314), extract the Program
ExeFS of the update (and of the base) with tools/vendor/macnativegames/extract_exefs.py, then analyse every NSO and
main.npdm of each ExeFS. --exefs skips both steps and analyses a directory that already holds the ExeFS (that path
needs only lz4, so any Python 3.12+ runs it).

The report holds names, sizes, hashes, build ids, service names, SVC numbers, version strings of at most 200
characters and symbol names. It never holds code or asset bytes, and key values are neither read into the report nor
printed. Writes <out>.json and the same facts as <out>.md.

Imports are compared against the host functions of runtime/*.c, read from the source text: every HOST_OVERRIDE and
HOST_OBSERVER whose first argument is a string literal or a macro that names one.
"""
import argparse
import contextlib
import hashlib
import io
import json
import re
import shutil
import struct
import subprocess
import sys
from collections import Counter, defaultdict
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
VENDOR = ROOT / 'tools' / 'vendor' / 'macnativegames'
sys.path.insert(0, str(ROOT))
sys.path.insert(0, str(ROOT / 'tools'))
sys.path.insert(0, str(VENDOR))

MAX_STR = 200            # longest string the report may carry
MAX_LIST = 4000          # longest symbol list
EXPECTED_UPDATE = 'v393216 (2.0.2)'
# nxnative 2.0.2 hashes: prefixes only; which of file / image they name is unknown, so every digest is tried.
NXNATIVE_202 = {'main': 'b1f12fd9', 'sdk': 'df7a3960'}
PROGRAM_IDS = {'base': '0100F43008C44000', 'update': '0100F43008C44800'}


def say(message):
    print(message, flush=True)


def clip(text, limit=MAX_STR):
    return text if len(text) <= limit else text[:limit - 3] + '...'


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def file_sha256(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as f:
        for chunk in iter(lambda: f.read(1 << 20), b''):
            h.update(chunk)
    return h.hexdigest()


# ---------------------------------------------------------------- unpack and extract

def progress_printer(label):
    shown = [-1]

    def progress(done, total):
        percent = done * 100 // max(total, 1)
        if percent != shown[0] and (percent % 5 == 0 or percent == 100):
            shown[0] = percent
            say(f'  {label}: {percent}%')
    return progress


def plain_container(source, work, tag):
    """The NSP/XCI to read: source itself, or its NSP unpacked into work (reused when already there at full size)."""
    source = Path(source)
    import ncz   # imports compression.zstd: Python 3.14
    if ncz.compressed(source) is None:
        return source
    target = Path(work) / f'{tag}.unpacked.nsp'
    want = ncz.unpacked_size(source)
    if target.is_file() and target.stat().st_size == want:
        say(f'{tag}: unpacked NSP already in {target}')
        return target
    say(f'{tag}: unpacking {source.name} ({want / 1e9:.2f} GB) into {target}')
    ncz.unpack(source, target, progress_printer(tag))
    return target


ZA_TITLES = ('0100F43008C44000', '0100F43008C44800')   # base game and 2.0.2 update title ids


def any_title_program_nca(records, update=False):
    """extract_exefs.program_nca with the TotK title ids removed: the one Program NCA (content type 0) of the file."""
    from extract_exefs import require
    # Z-A title ids only: a combined package also holds the DLC's and other titles' Program NCAs, which are skipped
    programs = [(r, h) for r, h in records if r['content_type'] == 0 and r['title_id'] in ZA_TITLES]
    require(len(programs) == 1, 'Expected exactly one Z-A Program NCA; other titles in the package are skipped')
    record, hdr = programs[0]
    if update:
        require(any(hdr[0x400 + i * 512 + 4] == 4 for i in range(4)), 'Expected a BKTR update, not a base game')
    return record, hdr


def extract_exefs(container, keys, work, tag, update):
    """ExeFS of the Program NCA in work/<tag>/exefs. Reuses an earlier extraction. Runs the vendored main() in
    this process with its TotK-only program_nca swapped for one that accepts any title."""
    out = Path(work) / tag / 'exefs'
    if (out / 'main').is_file() and (out / 'main.npdm').is_file():
        say(f'{tag}: ExeFS already extracted in {out}')
        return out
    # written beside its place and renamed once complete: a run stopped half way must not leave a folder that looks like
    # an extraction, nor one that stops every later run
    part = out.with_name('exefs.partial')
    for leftover in (out, part):
        if leftover.exists():
            shutil.rmtree(leftover)
    import extract_exefs as vendor
    say(f'{tag}: extracting ExeFS from {Path(container).name}')
    argv, original = sys.argv, vendor.program_nca
    sys.argv = ['extract_exefs.py', str(container), '--keys', str(keys), '--output', str(part)] + (
        ['--update'] if update else [])
    vendor.program_nca = any_title_program_nca
    try:
        with contextlib.redirect_stdout(io.StringIO()):   # its summary lists file hashes; the report has its own
            vendor.main()
    finally:
        sys.argv, vendor.program_nca = argv, original
    part.rename(out)
    say(f'{tag}: ExeFS in {out}')
    return out


# ---------------------------------------------------------------- NSO

def nso_header(raw):
    """Header facts of an NSO file and its segments decompressed, as (info, [text, rodata, data] bytes)."""
    import lz4.block
    if raw[:4] != b'NSO0':
        raise ValueError('not an NSO')
    flags = struct.unpack_from('<I', raw, 0xC)[0]
    segs, info = [], {}
    for i, name in enumerate(('text', 'rodata', 'data')):
        file_off, mem_off, dec_size = struct.unpack_from('<III', raw, 0x10 + i * 0x10)
        comp_size = struct.unpack_from('<I', raw, 0x60 + i * 4)[0]
        data = raw[file_off:file_off + comp_size]
        if flags & (1 << i):
            data = lz4.block.decompress(data, uncompressed_size=dec_size)
        stored = raw[0xA0 + i * 32:0xC0 + i * 32]
        checked = bool(flags & (8 << i))
        info[name] = {'mem_offset': mem_off, 'size': len(data), 'compressed_size': comp_size,
                      'lz4': bool(flags & (1 << i)), 'sha256': sha256(data),
                      'header_hash_checked': checked,
                      'header_hash_ok': (stored == hashlib.sha256(data).digest()) if checked else None}
        segs.append(data)
    info['bss_size'] = struct.unpack_from('<I', raw, 0x3C)[0]
    info['build_id'] = raw[0x40:0x60].hex()
    info['build_id_short'] = raw[0x40:0x48].hex()
    info['version'] = struct.unpack_from('<I', raw, 4)[0]
    return info, segs


def nso_digests(path):
    """Hashes that an external source might call 'the hash of main': file, text+rodata+data, memory image."""
    raw = Path(path).read_bytes()
    info, segs = nso_header(raw)
    return {'file': sha256(raw), 'segments': sha256(b''.join(segs))}, info, segs


def analyse_nso(path):
    """Report dict and the loaded recomp.nso.Nso of one NSO file."""
    from recomp.nso import Nso
    digests, info, segs = nso_digests(path)
    nso = Nso(path)
    digests['image'] = sha256(bytes(nso.image))
    report = {'name': Path(path).name, 'file_size': Path(path).stat().st_size, 'sha256': digests['file'],
              'sha256_segments': digests['segments'], 'sha256_image': digests['image'],
              'build_id': info['build_id'], 'nso_version': info['version'],
              'bss_size': info['bss_size'], 'image_size': nso.size,
              'segments': {k: info[k] for k in ('text', 'rodata', 'data')},
              'needed': [clip(n) for n in nso.needed],
              'dynsym_count': len(nso.syms), 'imports': len(nso.imports()), 'exports': len(nso.exports()),
              'relocs': {str(k): v for k, v in sorted(Counter(r[1] for r in nso.relocs).items())}}
    stem = Path(path).name
    for key, prefix in NXNATIVE_202.items():
        if stem == key or (key == 'sdk' and stem.startswith('sdk')):
            # nxnative names a build by its ModuleId (build id); the sha256 digests are checked too.
            hits = [k for k, v in {**digests, 'build_id': info['build_id']}.items() if v.startswith(prefix)]
            report['nxnative_202_expected_prefix'] = prefix
            report['nxnative_202_match'] = hits   # empty list: no match
    report['strings'] = rodata_strings(nso)
    return report, nso


# ---------------------------------------------------------------- strings

SDK_RE = re.compile(rb'(?:SDK MW\+Nintendo\+NintendoSDK[ -~]{0,120}|NintendoSDK[ -~]{0,100}'
                    rb'|SDK Version[ -~]{0,60})')
MW_RE = re.compile(rb'(?<![ -~])((?:Havok|Wwise|Oodle|NVN|FMOD|Bink|CRIWARE|PhysX|Opus|Vorbis|libvpx|libvorbis|'
                   rb'zstd|ZSTD|LZ4|zlib|OpenSSL|mbed ?TLS|curl|ICU|Unity|Simple ?DirectMedia|SQLite)'
                   rb'[ -~]{0,70}?\d+\.\d+[ -~]{0,30})(?![ -~])')
NVN_RE = re.compile(rb'(?<![ -~])(nvn[A-Z][A-Za-z0-9]{2,80})\x00')


def rodata_bytes(nso):
    off, size = nso.rodata
    return bytes(nso.image[off:off + size])


def rodata_strings(nso):
    """Version strings and nvn proc names of one module's rodata. Only strings of these patterns, each capped."""
    ro = rodata_bytes(nso)
    dec = lambda b: b.decode('ascii', 'replace')
    sdk = sorted({clip(dec(m.group(0)).strip()) for m in SDK_RE.finditer(ro)})[:20]
    mw = sorted({clip(dec(m.group(1)).strip()) for m in MW_RE.finditer(ro)})[:40]
    nvn = sorted({dec(m.group(1)) for m in NVN_RE.finditer(ro)})
    return {'sdk_version': sdk, 'middleware': mw, 'nvn_procs': nvn}


# ---------------------------------------------------------------- npdm

def trailing_ones(v):
    n = 0
    while v & 1:
        v >>= 1
        n += 1
    return n


def parse_services(blob):
    """Service access control entries: a control byte (bit 7 = may host, low 3 bits = name length - 1), then the name."""
    names, hosted, i = [], [], 0
    while i < len(blob):
        control = blob[i]
        n = (control & 7) + 1
        name = blob[i + 1:i + 1 + n]
        i += 1 + n
        if len(name) < n:
            break
        text = name.decode('ascii', 'replace')
        (hosted if control & 0x80 else names).append(text)
    return sorted(set(names)), sorted(set(hosted))


def parse_kernel_caps(blob):
    caps = struct.unpack_from(f'<{len(blob) // 4}I', blob)
    svcs, other = set(), []
    for c in caps:
        if c == 0xFFFFFFFF:
            continue
        kind = trailing_ones(c)
        if kind == 4:
            mask, index = (c >> 5) & 0xFFFFFF, c >> 29
            svcs.update(index * 24 + b for b in range(24) if mask >> b & 1)
        elif kind == 3:
            other.append({'type': 'thread_info', 'lowest_priority': c >> 4 & 0x3F, 'highest_priority': c >> 10 & 0x3F,
                          'min_core': c >> 16 & 0xFF, 'max_core': c >> 24 & 0xFF})
        elif kind == 13:
            other.append({'type': 'program_type', 'value': c >> 14 & 7})
        elif kind == 14:
            other.append({'type': 'kernel_version', 'major': c >> 19, 'minor': c >> 15 & 0xF})
        elif kind == 15:
            other.append({'type': 'handle_table_size', 'value': c >> 16 & 0x3FF})
        elif kind == 16:
            other.append({'type': 'misc_flags', 'value': c >> 17})
        else:
            other.append({'type': f'type{kind}', 'raw': f'{c:08x}'})
    counts = Counter(o['type'] for o in other)
    return {'allowed_svcs': sorted(svcs), 'svc_count': len(svcs), 'entries': other[:64],
            'entry_type_counts': dict(counts)}


def analyse_npdm(path):
    raw = Path(path).read_bytes()
    if raw[:4] != b'META':
        raise ValueError('main.npdm: no META magic')
    flags = raw[0xC]
    aci_off, aci_size, acid_off, acid_size = struct.unpack_from('<IIII', raw, 0x70)
    report = {'sha256': sha256(raw), 'size': len(raw),
              'name': clip(raw[0x20:0x30].rstrip(b'\0').decode('ascii', 'replace')),
              'product_code': clip(raw[0x30:0x40].rstrip(b'\0').decode('ascii', 'replace')),
              'flags': f'0x{flags:02x}', 'is_64bit': bool(flags & 1), 'address_space_type': flags >> 1 & 7,
              'main_thread_priority': raw[0xE], 'main_thread_core': raw[0xF],
              'system_resource_size': struct.unpack_from('<I', raw, 0x14)[0],
              'npdm_version': struct.unpack_from('<I', raw, 0x18)[0],
              'main_thread_stack_size': struct.unpack_from('<I', raw, 0x1C)[0]}
    aci = raw[aci_off:aci_off + aci_size]
    if aci[:4] != b'ACI0':
        raise ValueError('main.npdm: no ACI0 magic')
    report['title_id'] = f'{struct.unpack_from("<Q", aci, 0x10)[0]:016X}'
    fs_off, fs_size, srv_off, srv_size, kc_off, kc_size = struct.unpack_from('<6I', aci, 0x20)
    services, hosted = parse_services(aci[srv_off:srv_off + srv_size])
    report['services'] = services
    report['services_hosted'] = hosted
    report['kernel_caps'] = parse_kernel_caps(aci[kc_off:kc_off + kc_size])
    report['fs_access_size'] = fs_size
    acid = raw[acid_off:acid_off + acid_size]
    if acid[0x200:0x204] == b'ACID':
        report['acid'] = {'flags': f'0x{struct.unpack_from("<I", acid, 0x20C)[0]:08x}',
                          'title_id_min': f'{struct.unpack_from("<Q", acid, 0x210)[0]:016X}',
                          'title_id_max': f'{struct.unpack_from("<Q", acid, 0x218)[0]:016X}'}
    else:
        report['acid'] = None
    return report


# ---------------------------------------------------------------- host functions of the runtime

DEFINE_RE = re.compile(r'^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+((?:"(?:[^"\\\n]|\\.)*"[ \t]*)+)(?://.*)?$', re.M)
LITERAL_RE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
HOST_RE = re.compile(r'^[ \t]*(HOST_OVERRIDE|HOST_OBSERVER)[ \t]*\(\s*([^,]+?)\s*,', re.M)


def parse_host_functions(runtime_dir):
    """{'override': set, 'observer': set, 'unresolved': n} from the HOST_OVERRIDE / HOST_OBSERVER lines of runtime/*.c.
    The first argument is a string literal (adjacent literals join) or a macro defined as one, in any runtime file."""
    files = sorted(Path(runtime_dir).glob('*.[ch]'))
    texts = {p: p.read_text(encoding='utf-8', errors='replace') for p in files}
    macros = {}
    for text in texts.values():
        for m in DEFINE_RE.finditer(text):
            macros[m.group(1)] = ''.join(LITERAL_RE.findall(m.group(2)))
    found = {'override': set(), 'observer': set()}
    unresolved = 0
    for p, text in texts.items():
        if p.name == 'host.h':   # the macro definitions themselves
            continue
        for m in HOST_RE.finditer(text):
            arg = m.group(2)
            if arg.startswith('"'):
                name = ''.join(LITERAL_RE.findall(arg))
            else:
                name = macros.get(arg)
            if name:
                found['override' if m.group(1) == 'HOST_OVERRIDE' else 'observer'].add(name)
            else:
                unresolved += 1
    found['unresolved'] = unresolved
    return found


def known_nvn_procs(runtime_dir):
    p = Path(runtime_dir) / 'nvn_procs.inc'
    if not p.is_file():
        return set()
    return set(re.findall(r'^NVN_PROC\((\w+)\)', p.read_text(encoding='utf-8'), re.M))


# ---------------------------------------------------------------- symbols

def mangled_namespace(name):
    """Namespace prefix of an Itanium-mangled name for grouping: 'nn::fs' for _ZN2nn2fs8OpenFileE..., '(global)' for
    a mangled free function, '(c)' for an unmangled name."""
    if not name.startswith('_Z'):
        return '(c)'
    if not name.startswith('_ZN'):
        return '(global)'
    i, parts = 3, []
    while i < len(name) and name[i] in 'rVK':
        i += 1
    while i < len(name) and name[i].isdigit():
        j = i
        while j < len(name) and name[j].isdigit():
            j += 1
        n = int(name[i:j])
        parts.append(name[j:j + n])
        i = j + n
    if len(parts) <= 1:
        return parts[0] if parts else '(other)'
    return '::'.join(parts[:-1][:2])


def find_demangler():
    for exe in ('llvm-cxxfilt', 'c++filt'):
        path = shutil.which(exe)
        if path:
            return path
    return None


def demangle(names, exe):
    """Demangled names, in order, or None without a demangler or when it fails."""
    if not exe or not names:
        return None
    try:
        done = subprocess.run([exe], input='\n'.join(names) + '\n', capture_output=True, text=True,
                              encoding='utf-8', errors='replace', timeout=120)
    except (OSError, subprocess.SubprocessError):
        return None
    lines = done.stdout.splitlines()
    return [clip(x) for x in lines] if len(lines) == len(names) else None


def analyse_imports(modules, host):
    """modules: {name: Nso}. Imports of each module split by the module that exports them, compared with the host
    functions of the runtime."""
    exports = {}
    for name, nso in modules.items():
        for s in nso.exports():
            exports.setdefault(s[0], name)
    overridden = host['override'] | host['observer']
    result = {'host_overrides': len(host['override']), 'host_observers': len(host['observer']),
              'host_unresolved_macros': host['unresolved'], 'modules': {}}
    exe = find_demangler()
    result['demangler'] = Path(exe).name if exe else None
    used = set()
    for name, nso in modules.items():
        imports = sorted({s[0] for s in nso.imports()})
        used.update(imports)
        by_provider = defaultdict(list)
        for sym in imports:
            by_provider[exports.get(sym, '(unresolved)')].append(sym)
        entry = {'imports': len(imports), 'providers': {k: len(v) for k, v in sorted(by_provider.items())},
                 'overridden': sum(1 for s in imports if s in overridden),
                 'observed_only': sum(1 for s in imports if s in host['observer'] and s not in host['override'])}
        sdk = [s for s in by_provider.get('sdk', [])]
        missing = [s for s in sdk if s not in overridden]
        groups = Counter(mangled_namespace(s) for s in missing)
        entry['sdk_imports'] = len(sdk)
        entry['sdk_not_overridden'] = len(missing)
        entry['sdk_not_overridden_by_namespace'] = dict(sorted(groups.items(), key=lambda kv: (-kv[1], kv[0])))
        entry['sdk_not_overridden_symbols'] = [clip(s) for s in missing[:MAX_LIST]]
        entry['sdk_not_overridden_demangled'] = demangle(missing[:MAX_LIST], exe)
        entry['unresolved_symbols'] = [clip(s) for s in by_provider.get('(unresolved)', [])[:MAX_LIST]]
        result['modules'][name] = entry
    stale = sorted(overridden - used)
    result['runtime_overrides_unused_by_this_game'] = len(stale)
    result['runtime_overrides_unused_sample'] = [clip(s) for s in stale[:300]]
    return result


def analyse_nvn(main_strings, nvn_known):
    names = set(main_strings)
    known = sorted(names & nvn_known)
    unknown = sorted(names - nvn_known)
    return {'asked_by_main': len(names), 'known_to_runtime': len(known), 'unknown_to_runtime': len(unknown),
            'unknown_names': unknown[:MAX_LIST], 'runtime_knows_but_game_does_not_ask': len(nvn_known - names)}


# ---------------------------------------------------------------- ExeFS

NSO_NAMES = re.compile(r'^(main|rtld|sdk|subsdk\d+)$')


def analyse_exefs(exefs, runtime_dir=ROOT / 'runtime'):
    exefs = Path(exefs)
    report = {'files': {}, 'modules': [], 'npdm': None}
    modules = {}
    for p in sorted(exefs.iterdir()):
        if p.is_file():
            report['files'][p.name] = {'size': p.stat().st_size}
    for p in sorted(exefs.iterdir()):
        if p.is_file() and NSO_NAMES.match(p.name):
            r, nso = analyse_nso(p)
            report['modules'].append(r)
            modules[p.name] = nso
    npdm = exefs / 'main.npdm'
    if npdm.is_file():
        report['npdm'] = analyse_npdm(npdm)
    host = parse_host_functions(runtime_dir)
    nvn_known = known_nvn_procs(runtime_dir)
    report['imports'] = analyse_imports(modules, host)
    main = next((m for m in report['modules'] if m['name'] == 'main'), None)
    if main:
        report['nvn'] = analyse_nvn(main['strings']['nvn_procs'], nvn_known)
    # The proc list of main is the one that matters; keep the other modules' lists out of the module rows.
    for m in report['modules']:
        if m['name'] != 'main':
            m['strings']['nvn_procs'] = m['strings']['nvn_procs'][:50]
    return report


# ---------------------------------------------------------------- markdown

def render_md(report):
    out = ['# Z-A recon report', '', 'Metadata only: no code, assets or keys.', '']
    for tag, data in report['dumps'].items():
        out += [f'## {tag}', '']
        if data.get('error'):
            out += [f'Failed: {data["error"]}', '']
            continue
        npdm = data['npdm']
        if npdm:
            out += ['### main.npdm', '',
                    f'- title id {npdm["title_id"]}, name `{npdm["name"]}`, 64-bit {npdm["is_64bit"]}, '
                    f'address space type {npdm["address_space_type"]}, flags {npdm["flags"]}',
                    f'- main thread priority {npdm["main_thread_priority"]}, core {npdm["main_thread_core"]}, '
                    f'stack 0x{npdm["main_thread_stack_size"]:x}, system resource 0x{npdm["system_resource_size"]:x}',
                    f'- SVCs allowed ({npdm["kernel_caps"]["svc_count"]}): '
                    + ' '.join(f'{n:#x}' for n in npdm['kernel_caps']['allowed_svcs']),
                    f'- services ({len(npdm["services"])}): ' + ', '.join(npdm['services']),
                    f'- services hosted: ' + (', '.join(npdm['services_hosted']) or 'none'), '']
        out += ['### Modules', '', '| module | build id | text | rodata | data | bss | sha256 (file) | sha256 (segments) '
                '| sha256 (image) |', '|---|---|---|---|---|---|---|---|---|']
        for m in data['modules']:
            s = m['segments']
            out.append(f'| {m["name"]} | {m["build_id"][:40]} | 0x{s["text"]["size"]:x} | 0x{s["rodata"]["size"]:x} '
                       f'| 0x{s["data"]["size"]:x} | 0x{m["bss_size"]:x} | {m["sha256"]} | {m["sha256_segments"]} '
                       f'| {m["sha256_image"]} |')
        out.append('')
        for m in data['modules']:
            if 'nxnative_202_match' in m:
                out.append(f'- {m["name"]} vs nxnative 2.0.2 prefix {m["nxnative_202_expected_prefix"]}: '
                           + ('MATCH on ' + ', '.join(m['nxnative_202_match']) if m['nxnative_202_match']
                              else 'no match'))
        out.append('')
        for m in data['modules']:
            st = m['strings']
            if st['sdk_version'] or st['middleware']:
                out += [f'#### {m["name"]} strings', ''] + [f'- `{x}`' for x in st['sdk_version'] + st['middleware']]
                out.append('')
        imp = data['imports']
        out += ['### Imports vs runtime', '',
                f'Runtime host functions: {imp["host_overrides"]} overrides, {imp["host_observers"]} observers '
                f'({imp["host_unresolved_macros"]} lines with an unresolved first argument).', '']
        for name, e in imp['modules'].items():
            out.append(f'- {name}: {e["imports"]} imports, providers {e["providers"]}, {e["overridden"]} overridden; '
                       f'sdk imports not overridden: {e["sdk_not_overridden"]} of {e["sdk_imports"]}')
        main_entry = imp['modules'].get('main')
        if main_entry and main_entry['sdk_not_overridden_by_namespace']:
            out += ['', 'main: sdk imports not overridden, by namespace:', '']
            out += [f'- {k}: {v}' for k, v in list(main_entry['sdk_not_overridden_by_namespace'].items())[:80]]
        nvn = data.get('nvn')
        if nvn:
            out += ['', f'### NVN', '', f'main asks for {nvn["asked_by_main"]} procs; the runtime knows '
                    f'{nvn["known_to_runtime"]}, not {nvn["unknown_to_runtime"]}.']
            out += [f'- `{n}`' for n in nvn['unknown_names'][:200]]
        out.append('')
    return '\n'.join(out) + '\n'


# ---------------------------------------------------------------- main

def recon_dump(tag, exefs):
    say(f'{tag}: analysing {exefs}')
    return analyse_exefs(exefs)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--base', type=Path, help='base game 1.0.0 (.nsz/.nsp/.xci), program 0100F43008C44000')
    ap.add_argument('--update', type=Path, help=f'update (.nsz/.nsp), program 0100F43008C44800, expected {EXPECTED_UPDATE}')
    ap.add_argument('--keys', type=Path, help='prod.keys (read by the vendored extractor; never printed)')
    ap.add_argument('--work', type=Path, help='scratch directory outside the repo; kept for reuse')
    ap.add_argument('--out', required=True, type=Path, help='report.json; a .md is written next to it')
    ap.add_argument('--exefs', type=Path, help='analyse this already extracted ExeFS, skip unpack and extraction')
    args = ap.parse_args(argv)
    if not args.exefs and not ((args.base or args.update) and args.keys and args.work):
        ap.error('give --exefs, or --keys and --work with --base and/or --update')
    dumps = {}
    if args.exefs:
        dumps['exefs'] = recon_dump('exefs', args.exefs)
    else:
        args.work.mkdir(parents=True, exist_ok=True)
        for tag, source, is_update in (('update', args.update, True), ('base', args.base, False)):
            if not source:
                continue
            try:
                container = plain_container(source, args.work, tag)
                exefs = extract_exefs(container, args.keys, args.work, tag, is_update)
                dumps[tag] = recon_dump(tag, exefs)
                dumps[tag]['program_id_expected'] = PROGRAM_IDS[tag]
            except (ValueError, OSError, ImportError) as e:
                # the message may name a path but never key values: the extractor only reports missing key names
                dumps[tag] = {'error': clip(f'{type(e).__name__}: {e}', 400)}
                say(f'{tag}: failed: {dumps[tag]["error"]}')
    report = {'tool': 'tools/za_recon.py', 'expected_update': EXPECTED_UPDATE, 'dumps': dumps}
    args.out.parent.mkdir(parents=True, exist_ok=True)
    args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')
    md = args.out.with_suffix('.md')
    md.write_text(render_md(report), encoding='utf-8')
    say(f'wrote {args.out} and {md}')
    return 1 if any(d.get('error') for d in dumps.values()) else 0


if __name__ == '__main__':
    for stream in (sys.stdout, sys.stderr):
        if hasattr(stream, 'reconfigure'):
            stream.reconfigure(encoding='utf-8', errors='replace')
    sys.exit(main())
