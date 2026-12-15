"""Scan SPIR-V modules for what breaks on GPUs other than NVIDIA: NVIDIA-only capabilities and extensions, and
subgroup lane builtins without a subgroup capability. Optionally validates each module with spirv-val.

Reads every .spv under the given directories (a shader cache: translated game shaders) and, with --headers, the
runtime's own shaders compiled into runtime/*_spv.h. Read-only.

  python tests/spirv_scan.py [--headers] [--val] [--target-env vulkan1.3] [dir ...]

Exit 1 when a module uses an NVIDIA-only capability or extension, uses a lane builtin without a subgroup capability,
or (with --val) fails spirv-val. tools/xlate leaves Ryujinx's QueryHostSupportsViewportMask() and
QueryHostSupportsGeometryShaderPassthrough() at their default (true), and no VK_NV extension for them is enabled, so a
hit here is a module the device may reject: run it over a shader cache before changing those answers.
"""

import argparse
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAGIC = 0x07230203
OP_EXTENSION, OP_CAPABILITY, OP_DECORATE, OP_FUNCTION = 10, 17, 71, 54
DEC_BUILTIN = 11
# Capabilities only NVIDIA exposes (SPIR-V registry, *NV), by number.
NV_CAPS = {
    5251: 'GeometryShaderPassthroughNV', 5255: 'ShaderViewportMaskNV', 5259: 'ShaderStereoViewNV',
    5260: 'PerViewAttributesNV', 5265: 'FragmentFullyCoveredEXT/NV', 5266: 'MeshShadingNV',
    5282: 'ImageFootprintNV', 5284: 'FragmentBarycentricNV', 5288: 'ComputeDerivativeGroupQuadsNV',
    5297: 'GroupNonUniformPartitionedNV', 5340: 'RayTracingNV', 5373: 'CooperativeMatrixNV',
    5378: 'ShaderSMBuiltinsNV',
}
NV_BUILTINS = {5253: 'ViewportMaskNV', 5257: 'SecondaryPositionNV', 5258: 'SecondaryViewportMaskNV',
               5261: 'PositionPerViewNV', 5262: 'ViewportMaskPerViewNV'}
SUBGROUP_CAPS = {61, 62, 63, 64, 65, 66, 67, 68, 4423, 4431}   # GroupNonUniform*, SubgroupBallotKHR, SubgroupVoteKHR
LANE_BUILTINS = {36: 'SubgroupSize', 41: 'SubgroupLocalInvocationId', 4416: 'SubgroupEqMask',
                 4417: 'SubgroupGeMask', 4418: 'SubgroupGtMask', 4419: 'SubgroupLeMask', 4420: 'SubgroupLtMask'}


def words_of(data):
    if len(data) < 20 or len(data) % 4:
        return None
    w = struct.unpack(f'<{len(data) // 4}I', data)
    return w if w[0] == MAGIC else None


def literal_string(ops):
    raw = b''.join(struct.pack('<I', x) for x in ops)
    return raw.split(b'\0', 1)[0].decode('utf-8', 'replace')


def scan(words):
    """{caps, exts, builtins, problems} of one module, from its preamble up to the first OpFunction."""
    caps, exts, builtins = set(), set(), set()
    pos = 5
    while pos < len(words):
        n, op = words[pos] >> 16, words[pos] & 0xFFFF
        if n == 0 or pos + n > len(words) or op == OP_FUNCTION:
            break
        ops = words[pos + 1:pos + n]
        if op == OP_CAPABILITY and ops:
            caps.add(ops[0])
        elif op == OP_EXTENSION:
            exts.add(literal_string(ops))
        elif op == OP_DECORATE and len(ops) >= 3 and ops[1] == DEC_BUILTIN:
            builtins.add(ops[2])
        pos += n
    problems = [f'capability {NV_CAPS[c]} ({c})' for c in sorted(caps & NV_CAPS.keys())]
    problems += [f'extension {e}' for e in sorted(exts) if e.startswith('SPV_NV_')]
    problems += [f'builtin {NV_BUILTINS[b]} ({b})' for b in sorted(builtins & NV_BUILTINS.keys())]
    lanes = builtins & LANE_BUILTINS.keys()
    if lanes and not caps & SUBGROUP_CAPS:
        problems += [f'builtin {LANE_BUILTINS[b]} without a subgroup capability' for b in sorted(lanes)]
    return {'caps': caps, 'exts': exts, 'builtins': builtins, 'problems': problems}


def header_modules(runtime):
    """(name, words) of each runtime/*_spv.h."""
    for h in sorted(runtime.glob('*_spv.h')):
        nums = re.findall(r'0x([0-9a-fA-F]{8})', h.read_text(encoding='utf-8').split('{', 1)[-1])
        yield h.name, tuple(int(x, 16) for x in nums)


def file_modules(dirs):
    for d in dirs:
        for p in sorted(Path(d).rglob('*.spv')):
            w = words_of(p.read_bytes())
            if w:
                yield str(p), w


def spirv_val(words, target, tool):
    with tempfile.TemporaryDirectory() as tmp:
        f = Path(tmp) / 'm.spv'
        f.write_bytes(struct.pack(f'<{len(words)}I', *words))
        r = subprocess.run([tool, '--target-env', target, str(f)], capture_output=True, text=True)
        return None if r.returncode == 0 else (r.stdout + r.stderr).strip().splitlines()[0:3]


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('dirs', nargs='*', type=Path, help='directories searched for .spv files')
    ap.add_argument('--headers', action='store_true', help='also scan runtime/*_spv.h')
    ap.add_argument('--runtime', type=Path, default=ROOT / 'runtime')
    ap.add_argument('--val', action='store_true', help='run spirv-val on each module')
    ap.add_argument('--target-env', default='vulkan1.3')
    args = ap.parse_args(argv)
    tool = None
    if args.val:
        tool = shutil.which('spirv-val')
        if not tool:
            print('spirv_scan: spirv-val not found (package spirv-tools)')
            return 2
    mods = list(file_modules(args.dirs))
    if args.headers:
        mods += list(header_modules(args.runtime))
    bad = subgroup = lanes = 0
    for name, w in mods:
        r = scan(w)
        subgroup += bool(r['caps'] & SUBGROUP_CAPS)
        lanes += bool(r['builtins'] & LANE_BUILTINS.keys())
        problems = list(r['problems'])
        if tool:
            err = spirv_val(w, args.target_env, tool)
            if err:
                problems.append('spirv-val: ' + ' | '.join(err))
        if problems:
            bad += 1
            if bad <= 50:
                print(f'{name}: ' + '; '.join(problems))
    print(f'spirv_scan: {len(mods)} modules, {subgroup} with subgroup capabilities, {lanes} with lane builtins, '
          f'{bad} with problems')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
