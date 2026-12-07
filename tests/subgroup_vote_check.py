"""Check that translated shaders keep each subgroup ballot result in a variable (tools/xlate/patches/0018).

A Maxwell VOTE runs once, with the lanes active at that point, and later instructions read its register. The Ryujinx AST
optimizer used to propagate the ballot expression into every use, so a use inside a leader-only branch re-ran the ballot
with one active lane: GPU culling kernels then added 1 instead of the participant count to their counters, and
instances flickered (Lumiose station pillars, 2026-11-12). Patch 0018 keeps such results in variables.

The check reads every .spv in a shader cache directory and fails when a ballot result (OpGroupNonUniformBallot, then
OpCompositeExtract) is used by anything other than one OpStore into a variable. Shaders translated before the patch
fail it wherever a VOTE result had several uses.

  python tests/subgroup_vote_check.py <shader-cache dir>
"""

import struct
import sys
from pathlib import Path

OP_COMPOSITE_EXTRACT = 81
OP_STORE = 62
OP_BALLOT = 339


def check(path: Path) -> list[str]:
    data = path.read_bytes()
    if len(data) < 20 or len(data) % 4:
        return []
    words = struct.unpack(f"<{len(data) // 4}I", data)
    if words[0] != 0x07230203:
        return []
    insts = []
    pos = 5
    while pos < len(words):
        count = words[pos] >> 16
        if count == 0:
            break
        insts.append(words[pos:pos + count])
        pos += count
    ballots = {i[2] for i in insts if i[0] & 0xFFFF == OP_BALLOT}
    extracts = {i[2]: i[3] for i in insts if i[0] & 0xFFFF == OP_COMPOSITE_EXTRACT and i[3] in ballots}
    uses: dict[int, list[int]] = {e: [] for e in extracts}
    for i in insts:
        op = i[0] & 0xFFFF
        operands = i[1:]
        if op == OP_COMPOSITE_EXTRACT:
            operands = i[3:]   # skip the result type and result id
        if op == OP_STORE:
            operands = i[2:]   # the stored value; the pointer is not a use of a ballot
        for word in operands:
            if word in uses:
                uses[word].append(op)
    bad = []
    for result, ops in uses.items():
        if ops != [OP_STORE]:
            bad.append(f"%{result} (ballot %{extracts[result]}) used by ops {ops}")
    return bad


def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    failed = 0
    files = sorted(Path(sys.argv[1]).glob("*.spv"))
    for f in files:
        bad = check(f)
        if bad:
            failed += 1
            print(f"{f.name}: {len(bad)} ballot results used in place, first: {bad[0]}")
    print(f"{len(files)} shaders, {failed} with ballot results used in place")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
