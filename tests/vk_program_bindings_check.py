"""Run replay binding and indexed-draw accounting checks without Vulkan or game data."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "runtime/vk_exec_draw.c"

HARNESS = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "nvn_hmap.h"

#define NVN_STAGE_CS 5
#define NVN_PROG_MAGIC 1234
typedef struct { const uint8_t *control; uintptr_t data; } ShaderData;
typedef struct { uint64_t serial; uint32_t magic, nstage; ShaderData sd[6]; } prog_t;
typedef struct { const prog_t *prog; int32_t stages; } p_bind_program;
typedef struct {
    const prog_t *prog, *stage_prog[6];
    int program_skip, xfb_on, render_disabled, recorded, cb;
    struct { int image; } depth;
    struct { int raster_discard; } pipe;
} VkExec;
typedef struct { struct { uint32_t width, height; } extent; } VkRect2D;
static struct { uint32_t skip[3][16], draws; } vk_exec_frame;
static unsigned bind_gen;
static unsigned resolved, scissor_size = 1;
static int setting = -1;

static int rt_knob(const char *name, const char *fallback) {
    assert(strcmp(name, "DEPTH_ONLY") == 0);
    return setting < 0 ? atoi(fallback) : setting;
}
static void rt_fatal(const char *msg) { puts(msg); abort(); }
static void rt_log(const char *fmt, ...) { (void)fmt; }
static uint64_t nvn_new_serial(void) { static uint64_t serial = 100; return ++serial; }
static void vk_exec_resolve_targets(VkExec *ex) { (void)ex; resolved++; }
static VkRect2D vk_exec_scissor(const VkExec *ex) { (void)ex; return (VkRect2D){{scissor_size, scissor_size}}; }
"""

INDEX_HARNESS = r"""
enum { NVN_INDEX_TYPE_UNSIGNED_BYTE, NVN_INDEX_TYPE_UNSIGNED_SHORT, NVN_INDEX_TYPE_UNSIGNED_INT };
enum { VK_INDEX_TYPE_UINT16, VK_INDEX_TYPE_UINT32, VK_MUSE_CPU_READ, VK_MCLS_SCRATCH, VK_MUSE_IB };
typedef struct { int32_t prim, itype, count, base_vertex, base_instance, instances; uint64_t ibuf; } p_draw_idx;
typedef struct { uint64_t offset; int alloc, buffer, cls; } VkMemSpan;
static uint32_t c0_binst;
static int prepare_calls, issued;
static int vk_mem_resolve(uint64_t addr, uint64_t bytes, VkMemSpan *sp) {
    assert(bytes > 0);
    *sp = (VkMemSpan){.offset = addr & 1, .alloc = addr == 2};
    return addr != 0;
}
static int restart_for(VkExec *ex, int prim, int itype) { (void)ex; (void)prim; (void)itype; return 0; }
static int prepare_draw(VkExec *ex, int prim, int32_t count, int restart) {
    (void)ex; (void)prim; (void)count; (void)restart;
    prepare_calls++;
    return 1;
}
static void vk_mem_count(int cls, int kind, uint64_t bytes) { (void)cls; (void)kind; (void)bytes; }
static void bind_index(VkExec *ex, const void *data, uint64_t bytes, int type) {
    (void)ex; (void)data; (void)bytes; (void)type;
}
static void vkCmdBindIndexBuffer(int cb, int buffer, uint64_t offset, int type) {
    (void)cb; (void)buffer; (void)offset; (void)type;
}
static void vkCmdDrawIndexed(int cb, uint32_t count, uint32_t inst, uint32_t first, int32_t base, uint32_t base_inst) {
    (void)cb; (void)count; (void)inst; (void)first; (void)base; (void)base_inst;
    issued++;
}
static void trace_volume_draw(const VkExec *ex, const char *kind, uint32_t instances, uint32_t base) {
    (void)ex; (void)kind; (void)instances; (void)base;
}
static void mvobj_draw(VkExec *ex, const p_draw_idx *d, int buffer, uint64_t offset) {
    (void)ex; (void)d; (void)buffer; (void)offset;
}
#define VK_MEM_USE(span) ((void)(span))
#define VK_MEM_BOUND(span) ((void)(span))
"""

CASES = r"""
int main(int argc, char **argv) {
    if (argc == 2) setting = atoi(argv[1]);
    const int enabled = setting == 1;
    uint8_t control[6][0x718] = {{0}};
    for (uint32_t stage = 0; stage < 6; stage++)
        memcpy(control[stage] + 0x714, &stage, sizeof stage);
    const ShaderData vs = {control[0], (uintptr_t)control[0]};
    const ShaderData fs = {control[1], (uintptr_t)control[1]};
    const ShaderData cs = {control[5], (uintptr_t)control[5]};
    prog_t shared = {1, NVN_PROG_MAGIC, 1, {vs}};
    prog_t material = {2, NVN_PROG_MAGIC, 3, {vs, fs, cs}};
    VkExec ex = {0};

    bind_program(&ex, &(p_bind_program){&material, 63});
    assert(ex.prog == &material && compute_program(&ex) == &material);
    bind_program(&ex, &(p_bind_program){NULL, 1 << NVN_STAGE_CS});
    assert(ex.prog == &material && !compute_program(&ex));
    bind_program(&ex, &(p_bind_program){&material, 1 << NVN_STAGE_CS});
    assert(ex.prog == &material && compute_program(&ex) == &material);

    bind_program(&ex, &(p_bind_program){&shared, 1});
    const prog_t *combined = ex.prog;
    assert(combined && combined->nstage == 2 && ex.program_skip == W_PROGRAM);
    bind_program(&ex, &(p_bind_program){NULL, 2});
    const prog_t *depth = ex.prog;
    assert(enabled ? depth && depth->nstage == 1 : !depth && ex.program_skip == W_DEPTH_ONLY);
    ex.depth.image = 1;
    assert(draw_program_present(&ex) == enabled);

    bind_program(&ex, &(p_bind_program){&material, 2});
    assert(ex.prog == combined && ex.program_skip == W_PROGRAM);
    bind_program(&ex, &(p_bind_program){NULL, 2});
    assert(ex.prog == depth && draw_program_present(&ex) == enabled);
    ex.pipe.raster_discard = 1;
    assert(draw_program_present(&ex) == enabled);
    ex.pipe.raster_discard = 0;
    ex.depth.image = 0;
    assert(draw_program_present(&ex) == enabled);

    bind_program(&ex, &(p_bind_program){&material, 2});
    bind_program(&ex, &(p_bind_program){NULL, 1});
    assert(!ex.prog && ex.program_skip == W_NO_VS && !draw_program_present(&ex));
    bind_program(&ex, &(p_bind_program){&shared, 1});
    assert(ex.prog == combined);
    shared.magic = 0;
    bind_program(&ex, &(p_bind_program){NULL, 1 << NVN_STAGE_CS});
    assert(!compute_program(&ex) && ex.program_skip == W_NO_VS && !draw_program_present(&ex));
    bind_program(&ex, &(p_bind_program){NULL, 63});
    assert(!ex.prog && ex.program_skip == W_PROGRAM && !draw_program_present(&ex));
    assert(W_PROGRAM == 0 && W_NO_VS == 3 && W_DEPTH_ONLY == 11 && W_COMPUTE_PROGRAM == 12);
    assert(vk_exec_frame.skip[1][W_PROGRAM] == 1 && vk_exec_frame.skip[1][W_NO_VS] == 2);
    assert(vk_exec_frame.skip[1][W_DEPTH_ONLY] == (enabled ? 0 : 2));
    assert(vk_exec_frame.skip[1][W_FRAGMENTLESS] == (enabled ? 0 : 2));
    assert(resolved == (enabled ? 3u : 7u));
    scissor_size = 0;
    assert(!draw_program_present(&ex) && vk_exec_frame.skip[1][W_PROGRAM] == 1);
    assert(bind_gen == 12);

    p_draw_idx indexed = {.itype = NVN_INDEX_TYPE_UNSIGNED_SHORT, .count = 3, .ibuf = 0};
    op_draw_idx(&ex, &indexed);  // unbacked
    indexed.ibuf = 1;
    op_draw_idx(&ex, &indexed);  // misaligned
    indexed.ibuf = 2;
    indexed.itype = NVN_INDEX_TYPE_UNSIGNED_BYTE;
    op_draw_idx(&ex, &indexed);  // byte indices in device-local memory
    assert(vk_exec_frame.skip[1][W_INDEX] == 3);
    assert(!prepare_calls && !issued && !vk_exec_frame.draws);
    indexed.itype = NVN_INDEX_TYPE_UNSIGNED_SHORT;
    indexed.base_instance = 7;
    op_draw_idx(&ex, &indexed);
    assert(prepare_calls == 1 && issued == 1 && vk_exec_frame.draws == 1);
    assert(c0_binst == 7);
    warn_once(W_RESTART, "a draw using a fallback still executes");
    assert(!vk_exec_frame.skip[1][W_RESTART]);
    const uint32_t counts[] = {2, 1, 4};
    assert(test_set1_start(counts, 2, 2) == 3);  // no fragment descriptors
    assert(test_set1_start(counts, 3, 2) == 3);  // fragment descriptors follow
    assert(test_set1_start(counts, 3, 0) == 0);  // empty set 0
    printf("DEPTH_ONLY=%s: NVN program binding and skip counters passed\n", argc == 2 ? argv[1] : "default");
}
"""


def main():
    src = SOURCE.read_text(encoding="utf-8")

    def section(start, end):
        first = src.index(start)
        return src[first:src.index(end, first)]

    # Compile the actual replay selection and diagnostic functions in isolation from GPU calls.
    harness = HARNESS + section("enum { W_PROGRAM", "static void *grow")
    harness += section("static int find_stage_scan", "// Texture and image types")
    harness += section("static const prog_t *live_prog(const prog_t *p);", "static void op_dispatch(")
    harness += section("typedef struct { const prog_t *p[6];", "void vk_exec_op_draw(")
    harness += section("static int draw_program_present", "// Pass, shaders")
    harness += INDEX_HARNESS + section("static void op_draw_idx(", "// DrawElementsIndirect:")
    harness += """
static uint32_t test_set1_start(const uint32_t *counts, uint32_t count, uint32_t set0_bindings) {
    const uint32_t n_sets = 2, hi[] = {set0_bindings, count};
    uint32_t nd = 0, d0[2] = {0};
    for (uint32_t i = 0; i < count; i++) {
        uint32_t cnt = counts[i];
"""
    harness += section("        nd += cnt;", "    // Under the validation layer")
    harness += "    return d0[1];\n}\n" + CASES

    build = ROOT / "build"
    build.mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="vk-program-check-", dir=build) as tmp:
        source, binary = Path(tmp) / "check.c", Path(tmp) / "check.exe"
        source.write_text(harness, encoding="utf-8")
        clang = ROOT / "toolchain/llvm-mingw/bin/clang.exe"
        subprocess.run([clang, "-std=gnu17", "-Wall", "-Wextra", "-Werror", "-I", ROOT / "runtime",
                        source, "-o", binary], check=True)
        for args in ([], ["0"], ["1"]):
            subprocess.run([binary, *args], check=True)


if __name__ == "__main__":
    main()
