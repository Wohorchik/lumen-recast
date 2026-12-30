"""A setting read through cfg_bool/int/value/double needs a row in cfg.c, or the game stops at that read.

Reads guarded by a cfg_get of the same name are listed in GUARDED. Run: python tests/cfg_rows_check.py
"""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1] / "runtime"
GUARDED = {"TOTK_SPIN", "TOTK_VRAM_HEADROOM"}

rows = set(re.findall(r'\{\s*"(?:TOTK_)?([A-Z0-9_]+)"\s*,', (ROOT / "cfg.c").read_text(encoding="utf-8")))
bad = []
for path in sorted(ROOT.rglob("*")):
    if path.suffix not in (".c", ".cpp", ".h"):
        continue
    text = path.read_text(encoding="utf-8", errors="replace")
    for name in re.findall(r'cfg_(?:bool|int|value|double)\(\s*"(TOTK_[A-Z0-9_]+)"', text):
        if name[5:] not in rows and name not in GUARDED:
            bad.append(f"{path.relative_to(ROOT)}: {name}")
if bad:
    sys.exit("cfg_rows_check: settings read without a row in cfg.c:\n  " + "\n  ".join(bad))
print("cfg_rows_check: ok")
