"""Check that the guest sites the Z-A frame timing hooks (runtime/frame_rate.c) still exist in a generated tree.

    python tools/verify_za_fps_sites.py --gen <generated dir> [--exefs <ExeFS dir>]

- every hooked function address has a lifted function f_<address> in the generated C (a function hook only fires at the
  start of a lifted function);
- recomp/gen.py still carries the trace hook at 0x7001B29778 and recomp/patches-v202.txt the fps60 site
  `1b296d8 39c08134 52800014`;
- with --exefs, the main module's Build ID is the 2.0.2 one (installer/za_check.py).
Exit 0 when everything holds, 1 otherwise. Sites that need a decompiler check (what the code at them does) are listed in
docs/za-frame-timing.md.
"""
import argparse
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# address: what the hook there is for
HOOKS = {
    0x700102D380: 'timeline player: set time (timeline speed)',
    0x7001517E30: 'script object lookup (scene60)',
    0x7000AE3CB0: 'FObj_Move_To (scene60)',
    0x7001E75B20: 'animation gate A',
    0x7001E75B78: 'animation gate A2',
    0x70029019F8: 'animation gate B',
    0x7001B29660: 'function holding the fps60 site and the trace call (0x1b296d8, 0x7001B29778)',
    0x70029F4214: 'timer channel fill (telemetry reads its arguments at the call site)',
}
GEN_TRACE = '0x7001B29778'
PATCH_LINE = re.compile(r'^site\s+fps60\s+main\s+1b296d8\s+39c08134\s+52800014\b', re.M)


def check(gen, exefs=None):
    problems = []
    text = ''
    for path in sorted(Path(gen).rglob('*.c')):
        text += path.read_text(encoding='utf-8', errors='replace')
    for addr, what in HOOKS.items():
        if not re.search(r'\bf_%x\b' % addr, text, re.I):
            problems.append(f'{addr:#x} ({what}): no f_{addr:x} in {gen}')
    gen_py = (ROOT / 'recomp' / 'gen.py').read_text(encoding='utf-8')
    if GEN_TRACE.lower() not in gen_py.lower() or 'rt_za_trace_step' not in gen_py:
        problems.append(f'recomp/gen.py: the trace hook at {GEN_TRACE} is gone')
    patches = (ROOT / 'recomp' / 'patches-v202.txt').read_text(encoding='utf-8')
    if not PATCH_LINE.search(patches):
        problems.append('recomp/patches-v202.txt: the fps60 site `1b296d8 39c08134 52800014` is gone')
    if exefs:
        sys.path.insert(0, str(ROOT / 'installer'))
        import za_check
        try:
            za_check.check_main(Path(exefs) / 'main')
        except za_check.VersionMismatch as e:
            problems.append(str(e))
    return problems


def main(argv=None):
    ap = argparse.ArgumentParser()
    ap.add_argument('--gen', required=True, help='the generated C tree (the --gen directory of recomp/gen.py)')
    ap.add_argument('--exefs', help='ExeFS directory with main')
    args = ap.parse_args(argv)
    problems = check(args.gen, args.exefs)
    for p in problems:
        print(p)
    print(f'verify_za_fps_sites: {len(HOOKS)} hook sites, {len(problems)} problems')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
