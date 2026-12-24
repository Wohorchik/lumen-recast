"""Exercise texture copy replay with a CPU-only Vulkan command recorder.

Usage: python tests/vk_depth_copy_check.py [--cc <clang>] [--deps <include directory with vulkan/>]
"""
import argparse
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

HARNESS = r"""
#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <vulkan/vulkan_core.h>

typedef struct { VkFormat vk, ideal; int depth, stencil, expand_rgb, astc_bw; } TexVkFormat;
typedef struct {
    VkFormat format;
    VkImageAspectFlags aspect;
    VkImageType type;
    VkImage image;
    uint32_t width, height, depth, levels, layers, scale, samples;
} VkTexImage;
typedef struct { struct { int format; } d; const VkTexImage *img; } tex_t;
typedef struct { int set_levels, set_layers; uint32_t base_level, min_layer; } view_t;
typedef struct { int32_t xoffset, yoffset, zoffset, width, height, depth; } NVNcopyRegion;
typedef struct { const tex_t *src, *dst; view_t sv, dv; int has_sv, has_dv; NVNcopyRegion sr, dr; int flags; } p_copy_t2t;
typedef struct { VkCommandBuffer cb; int recorded; } VkExec;
enum { W_FORMAT, W_REGION, W_COPY, NVN_COPY_FLAGS_LINEAR_FILTER_BIT = 1 };
static unsigned warnings, copies, blits, regions, writes, barriers;
static struct { uint64_t ds_copies, ds_blits; } vk_exec_frame;
static int blit_supported = 1;
static VkImageAspectFlags copied[2];

static void warn_once(int reason, const char *fmt, ...) { (void)reason; (void)fmt; warnings++; }
static uint32_t max1(uint32_t n) { return n ? n : 1; }
static int tex_vk_format(int format, TexVkFormat *f) {
    if (format == 0x35) {
        *f = (TexVkFormat){.vk = VK_FORMAT_D32_SFLOAT_S8_UINT, .ideal = VK_FORMAT_D24_UNORM_S8_UINT,
                           .depth = 1, .stencil = 1};
    } else {
        *f = (TexVkFormat){.vk = VK_FORMAT_R8G8B8A8_UNORM, .ideal = VK_FORMAT_R8G8B8A8_UNORM};
    }
    return 1;
}
static int nvn_fmt_bpb(int format, int *bw, int *bh) { (void)format; *bw = *bh = 1; return 4; }
static const VkTexImage *vk_texture_get(const tex_t *t) { return t->img; }
static void vk_texture_gpu_written(const tex_t *t) { (void)t; writes++; }
static void vk_exec_pass_end(VkExec *ex) { (void)ex; }
static void vk_exec_barrier(VkExec *ex) { (void)ex; barriers++; }
static struct { VkPhysicalDevice phys; } device;
#define vk_ctx() (&device)
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(VkPhysicalDevice d, VkFormat f, VkFormatProperties *p) {
    (void)d; (void)f;
    *p = (VkFormatProperties){.optimalTilingFeatures = blit_supported ?
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT : 0};
}
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d,
                                         VkImageLayout dl, uint32_t n, const VkImageCopy *p) {
    (void)cb; (void)s; (void)sl; (void)d; (void)dl;
    copies++; regions = n;
    for (uint32_t i = 0; i < n; i++) {
        assert(p[i].srcSubresource.aspectMask == p[i].dstSubresource.aspectMask);
        assert(p[i].extent.width == 1920 && p[i].extent.height == 1080);
        copied[i] = p[i].srcSubresource.aspectMask;
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdBlitImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d,
                                         VkImageLayout dl, uint32_t n, const VkImageBlit *p, VkFilter filter) {
    (void)cb; (void)s; (void)sl; (void)d; (void)dl;
    assert(filter == VK_FILTER_NEAREST);
    blits++; regions = n;
    for (uint32_t i = 0; i < n; i++) {
        assert(p[i].srcSubresource.aspectMask == p[i].dstSubresource.aspectMask);
        assert(p[i].srcOffsets[1].x == 1920 && p[i].dstOffsets[1].x == 480);
        copied[i] = p[i].srcSubresource.aspectMask;
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdResolveImage(VkCommandBuffer cb, VkImage s, VkImageLayout sl, VkImage d,
                                            VkImageLayout dl, uint32_t n, const VkImageResolve *p) {
    (void)cb; (void)s; (void)sl; (void)d; (void)dl; (void)n; (void)p;
    assert(0 && "depth/stencil must not use a color resolve");
}
"""

CASES = r"""
int main(void) {
    VkTexImage src = {.format = VK_FORMAT_D32_SFLOAT_S8_UINT,
        .aspect = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT,
        .type = VK_IMAGE_TYPE_2D, .width = 1920, .height = 1080, .depth = 1,
        .levels = 1, .layers = 1, .scale = 1, .samples = 1};
    VkTexImage dst = src;
    tex_t from = {{0x35}, &src}, to = {{0x35}, &dst};
    p_copy_t2t command = {.src = &from, .dst = &to, .sr = {.width = 1920, .height = 1080, .depth = 1},
                          .dr = {.width = 1920, .height = 1080, .depth = 1}};
    VkExec ex = {0};
    Sub sub;
    assert(!sub_resolve(&from, NULL, 0, &command.sr, 1, 0, &sub));
    assert(warnings == 1);
    copy_t2t(&ex, &command);
    assert(copies == 1 && blits == 0 && regions == 2 && barriers == 1 && writes == 1);
    assert(copied[0] == VK_IMAGE_ASPECT_DEPTH_BIT && copied[1] == VK_IMAGE_ASPECT_STENCIL_BIT);
    dst.width = 480; dst.height = 270;
    command.dr.width = 480; command.dr.height = 270;
    command.flags = NVN_COPY_FLAGS_LINEAR_FILTER_BIT;
    copy_t2t(&ex, &command);
    assert(copies == 1 && blits == 1 && regions == 2 && barriers == 2 && writes == 2);
    assert(copied[0] == VK_IMAGE_ASPECT_DEPTH_BIT && copied[1] == VK_IMAGE_ASPECT_STENCIL_BIT);
    blit_supported = 0;
    copy_t2t(&ex, &command);
    assert(blits == 1 && warnings == 2 && writes == 2 && barriers == 2);
    src.samples = 4;
    copy_t2t(&ex, &command);
    assert(warnings == 3 && writes == 2 && ex.recorded == 2);
    assert(vk_exec_frame.ds_copies == 1 && vk_exec_frame.ds_blits == 1);
}
"""


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--cc", default=ROOT / "toolchain/llvm-mingw/bin/clang.exe")
    ap.add_argument("--deps", type=Path, default=ROOT / "toolchain/deps-mingw/include")
    args = ap.parse_args()
    source = (ROOT / "runtime/vk_exec_xfer.c").read_text(encoding="utf-8")
    start = source.index("typedef struct {\n    const VkTexImage *img;")
    first = source[start:source.index("// Buffer side", start)]
    start = source.index("static uint32_t image_copy_aspects(")
    second = source[start:source.index("// ---- buffer to buffer", start)]
    with tempfile.TemporaryDirectory(prefix="vk-depth-copy-", dir=ROOT / "build") as tmp:
        c_file, executable = Path(tmp) / "check.c", Path(tmp) / "check.exe"
        c_file.write_text(HARNESS + first + second + CASES, encoding="utf-8")
        subprocess.run([args.cc, "-Wall", "-Wextra", "-Werror", "-I", args.deps, c_file, "-o", executable], check=True)
        subprocess.run([executable], check=True)
    print("depth/stencil copy: fallback, both planes, scaled nearest and rejection cases passed")


if __name__ == "__main__":
    main()
