"""verify_za_fps_sites.py on a synthetic generated tree: complete passes, a missing function fails."""
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import verify_za_fps_sites as v  # noqa: E402


def main():
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / 'main_0000.c'
        c.write_text(''.join(f'void f_{a:x}(Cpu *c);\n' for a in v.HOOKS))
        assert v.check(d) == [], v.check(d)
        c.write_text(''.join(f'void f_{a:x}(Cpu *c);\n' for a in list(v.HOOKS)[1:]))
        bad = v.check(d)
        assert len(bad) == 1 and '700102d380' in bad[0].lower(), bad
    print('verify_za_fps_sites_test: ok')


if __name__ == '__main__':
    main()
