"""Synthetic modules for tests/spirv_scan.py: a clean compute shader passes; an NVIDIA-only capability, an SPV_NV
extension, an NV builtin and a lane builtin without a subgroup capability are reported. With spirv-val on PATH the
clean modules are also validated for Vulkan 1.3.

  python tests/spirv_scan_test.py
"""
import shutil
import struct
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import spirv_scan  # noqa: E402


def string(s):
    b = s.encode() + b'\0'
    b += b'\0' * (-len(b) % 4)
    return list(struct.unpack(f'<{len(b) // 4}I', b))


def module(caps=(), exts=(), lane_builtin=None):
    """A GLCompute main that does nothing; optionally declares a variable decorated with a lane builtin."""
    ins = []

    def op(code, *w):
        ins.append([(len(w) + 1) << 16 | code, *w])

    VOID, FN, MAIN, LABEL, U32, PTR, VAR = 1, 2, 3, 4, 5, 6, 7
    for c in (1, *caps):
        op(17, c)                                   # OpCapability
    for e in exts:
        op(10, *string(e))                          # OpExtension
    op(14, 0, 1)                                    # OpMemoryModel Logical GLSL450
    iface = [VAR] if lane_builtin is not None else []
    op(15, 5, MAIN, *string('main'), *iface)        # OpEntryPoint GLCompute
    op(16, MAIN, 17, 1, 1, 1)                       # OpExecutionMode LocalSize 1 1 1
    if lane_builtin is not None:
        op(71, VAR, 11, lane_builtin)               # OpDecorate BuiltIn
    op(19, VOID)                                    # OpTypeVoid
    op(33, FN, VOID)                                # OpTypeFunction
    if lane_builtin is not None:
        op(21, U32, 32, 0)                          # OpTypeInt 32 unsigned
        op(32, PTR, 1, U32)                         # OpTypePointer Input
        op(59, PTR, VAR, 1)                         # OpVariable Input
    op(54, VOID, MAIN, 0, FN)                       # OpFunction
    op(248, LABEL)                                  # OpLabel
    op(253)                                         # OpReturn
    op(56)                                          # OpFunctionEnd
    words = [spirv_scan.MAGIC, 0x00010300, 0, 8, 0]
    for i in ins:
        words += i
    return tuple(words)


def main():
    fails = 0

    def expect(name, words, want_problem):
        nonlocal fails
        got = spirv_scan.scan(words)['problems']
        ok = bool(got) == want_problem
        print(('ok  ' if ok else 'FAIL') + f' {name}: {got or "clean"}')
        fails += not ok

    clean = module()
    lane_ok = module(caps=(61,), lane_builtin=41)
    expect('clean compute', clean, False)
    expect('lane id with GroupNonUniform', lane_ok, False)
    expect('lane id without a subgroup capability', module(lane_builtin=41), True)
    expect('ShaderViewportMaskNV', module(caps=(5255,), exts=('SPV_NV_viewport_array2',)), True)
    expect('SPV_NV extension alone', module(exts=('SPV_NV_geometry_shader_passthrough',)), True)
    expect('ViewportMaskNV builtin', module(lane_builtin=5253), True)

    # The command line: a directory with one clean and one NV module exits 1; the clean one alone exits 0.
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        (d / 'a.spv').write_bytes(struct.pack(f'<{len(clean)}I', *clean))
        rc = spirv_scan.main([str(d)])
        fails += rc != 0
        nv = module(caps=(5255,), exts=('SPV_NV_viewport_array2',))
        (d / 'sub').mkdir()
        (d / 'sub' / 'b.spv').write_bytes(struct.pack(f'<{len(nv)}I', *nv))
        rc = spirv_scan.main([str(d)])
        fails += rc != 1

    tool = shutil.which('spirv-val')
    if tool:
        for name, w in (('clean', clean), ('lane id', lane_ok)):
            err = spirv_scan.spirv_val(w, 'vulkan1.3', tool)
            print(('ok  ' if not err else 'FAIL') + f' spirv-val {name}: {err or "valid"}')
            fails += bool(err)
    else:
        print('spirv-val not on PATH: validation of the synthetic modules skipped')
    print(f'spirv_scan_test: {"FAILED" if fails else "ok"}')
    return 1 if fails else 0


if __name__ == '__main__':
    sys.exit(main())
