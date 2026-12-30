// Frame generation inputs: see vk_fg_inputs.h. Roadmap 4.1: the inputs DLSS-G (4.2, KarPur's vk_slfg.cpp) and FSR 3's
// frame interpolation (4.4) share. Nothing here generates frames.
//
// Threads. The replay (the submitting thread, or the replay thread with TOTK_REPLAY_ASYNC) records the copies into
// its own command buffer and fills slot W.ws; vk_fg_inputs_frame_end hands that slot's number to the present job
// (vk_backend.c PresentJob.fg), whose mutex orders the slot's fields before the present thread reads them. The replay
// writes the slot again FG_SLOTS frames later: by then that present was submitted (every submission first waits for
// the queued present, vk_present_drain), and the barrier before each copy orders the GPU's writes after its reads (one
// queue). Images that change size are handed to vk_defer_image, which frees them once the GPU is past every
// submission recorded so far, from whichever thread.
//
// Layouts. Every image here stays in GENERAL, like the back end's own (vk_dlaa.c); a new one is moved from UNDEFINED
// in the command buffer that first writes it.
#include "vk_fg_inputs.h"
#include "vk_slfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "nvn_api.h"

typedef struct {
    VkImage img;
    VmaAllocation mem;
    VkImageView view;
    uint32_t w, h;
    VkFormat fmt;
    VkImageUsageFlags usage;
    int fresh;                   // created, still UNDEFINED: the next user moves it to GENERAL
} Img;

#define USE_RW (VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)

static struct Slot {
    Img depth, mv, hud;
    VkBuffer zbuf;               // the depth aspect on its way to the R32F image (an image copy cannot change aspect)
    VmaAllocation zmem;
    VkDeviceSize zsize;
    FgFrame f;
} S[FG_SLOTS];

static struct {                  // the replay's frame
    int ws;                      // the slot this frame writes
    int scene, hud_done, aa_seen, aa_hdr;
    FgSrc aa;                    // the AA draw's target
    double cur[16], prev[16];
    int cam, prev_ok;
    uint64_t frames, scenes, huds, logged_depth_fmt, logged_hud_fmt;
} W;

static struct {                  // the present thread
    int slot, have;
    uint64_t frame;
    FgFrame cur;
    Img win[2];                  // the window-encoded HUD-less picture, two so one present's never overwrites the last's
    int wi;
    unsigned said;               // window_why reasons logged (bit per reason)
    // TOTK_FG_INPUTS_DUMP
    long long dump_at;           // -1 none
    int dump_pending, dumped;
    VkBuffer db[4];              // depth, mv, hudless, window
    VmaAllocation dm[4];
    VkDeviceSize ds[4];
    FgFrame dumpf;
} P = {.slot = -1, .dump_at = -2};

// Frame generation is switched while the game runs: the replay takes the change between two frames
// (vk_fg_inputs_frame_end), so one frame is never half with inputs and half without.
static int g_on = -1;

static int wanted(void) {
    static int knob = -1;
    if (knob < 0) knob = rt_knob("FG_INPUTS", "0") != 0;
    return knob || (slfg_requested() >= 2 && slfg_active());   // frame generation (vk_slfg.cpp) lives on these copies
}

static void update_on(void) {
    int was = __atomic_load_n(&g_on, __ATOMIC_ACQUIRE), on = wanted();
    if (on != was) {
        __atomic_store_n(&g_on, on, __ATOMIC_RELEASE);
        if (on)
            rt_log("fg inputs: on (TOTK_FG_INPUTS=1): depth, motion vectors, camera and the HUD-less picture are copied "
                   "each frame for frame generation; the picture on screen is unchanged%s",
                   rt_knob("FG_INPUTS_SHOW", "0") ? ", except TOTK_FG_INPUTS_SHOW=1 shows the HUD-less picture" : "");
        else if (was > 0)
            rt_log("fg inputs: off (frame generation turned off)");
    }
}

int vk_fg_inputs_on(void) {
    if (__atomic_load_n(&g_on, __ATOMIC_ACQUIRE) < 0) update_on();
    return __atomic_load_n(&g_on, __ATOMIC_ACQUIRE);
}

static void full_barrier(VkCommandBuffer cb) {
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                           .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(cb, &di);
}

static void to_general(VkCommandBuffer cb, Img *i) {
    if (!i->fresh) return;
    i->fresh = 0;
    VkImageMemoryBarrier2 b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
                               .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                               .image = i->img, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .imageMemoryBarrierCount = 1,
                           .pImageMemoryBarriers = &b};
    vkCmdPipelineBarrier2(cb, &di);
}

static void drop_img(Img *i) {
    if (i->view) vk_defer_view(i->view);
    if (i->img) vk_defer_image(i->img, i->mem);
    memset(i, 0, sizeof *i);
}

// i holds a w x h image of fmt (made anew, the old one deferred, when either changed). 0: it could not be made.
static int ensure_img(Img *i, uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage) {
    if (i->img && i->w == w && i->h == h && i->fmt == fmt) return 1;
    drop_img(i);
    const VkCtx *c = vk_ctx();
    VkImageCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = fmt,
                            .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT,
                            .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage,
                            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateImage(c->vma, &ii, &ai, &i->img, &i->mem, NULL) != VK_SUCCESS) {
        memset(i, 0, sizeof *i);
        return 0;
    }
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = i->img,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = fmt,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    if (vkCreateImageView(c->device, &vi, NULL, &i->view) != VK_SUCCESS) {
        vmaDestroyImage(c->vma, i->img, i->mem);
        memset(i, 0, sizeof *i);
        return 0;
    }
    i->w = w, i->h = h, i->fmt = fmt, i->usage = usage, i->fresh = 1;
    return 1;
}

static int ensure_zbuf(struct Slot *s, VkDeviceSize size) {
    if (s->zbuf && s->zsize >= size) return 1;
    if (s->zbuf) vk_defer_buffer(s->zbuf, s->zmem);
    s->zbuf = VK_NULL_HANDLE, s->zsize = 0;
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE};
    if (vmaCreateBuffer(vk_ctx()->vma, &bi, &ai, &s->zbuf, &s->zmem, NULL) != VK_SUCCESS) {
        s->zbuf = VK_NULL_HANDLE;
        return 0;
    }
    s->zsize = size;
    return 1;
}

// ---------------------------------------------------------------- the replay

void vk_fg_inputs_camera(const double cur[16], const double prev[16]) {
    if (!vk_fg_inputs_on()) return;
    W.cam = cur != NULL, W.prev_ok = cur && prev;
    if (cur) memcpy(W.cur, cur, sizeof W.cur);
    if (cur && prev) memcpy(W.prev, prev, sizeof W.prev);
}

int vk_fg_inputs_scene(VkCommandBuffer cb, const FgSrc *z, VkImage mv, uint32_t w, uint32_t h, uint32_t rw, uint32_t rh,
                       float jx, float jy, int reset, int depth_inv) {
    if (!vk_fg_inputs_on() || !z || !z->image || !mv) return 0;
    // the depth aspect of D32_SFLOAT(_S8_UINT) reaches a buffer as one float per texel; D16 and D24 would need a
    // conversion pass (not seen in Z-A)
    if (z->format != VK_FORMAT_D32_SFLOAT && z->format != VK_FORMAT_D32_SFLOAT_S8_UINT) {
        if (!W.logged_depth_fmt++)
            rt_log("fg inputs: scene depth format %d is not D32F: no inputs while it is used", (int)z->format);
        return 0;
    }
    if (rw > w) rw = w;
    if (rh > h) rh = h;
    if (rw > z->width) rw = z->width;
    if (rh > z->height) rh = z->height;
    if (!rw || !rh) return 0;
    struct Slot *s = &S[W.ws];
    // the targets' size: Z-A's dynamic resolution changes the drawn rectangle, not the images
    uint32_t iw = z->width > w ? z->width : w, ih = z->height > h ? z->height : h;
    if (!ensure_img(&s->depth, iw, ih, VK_FORMAT_R32_SFLOAT, USE_RW | VK_IMAGE_USAGE_STORAGE_BIT) ||
        !ensure_img(&s->mv, iw, ih, VK_FORMAT_R16G16_SFLOAT, USE_RW | VK_IMAGE_USAGE_STORAGE_BIT) ||
        !ensure_zbuf(s, (VkDeviceSize)iw * ih * 4)) {
        static int said;
        if (!said++) rt_log("fg inputs: work images of %ux%u could not be made: no inputs", iw, ih);
        return 0;
    }
    full_barrier(cb);   // what wrote the depth and the vectors (DLSS read them) and what last read this slot are done
    to_general(cb, &s->depth), to_general(cb, &s->mv);
    VkBufferImageCopy zc = {.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, z->level, z->layer, 1},
                            .imageExtent = {rw, rh, 1}};
    vkCmdCopyImageToBuffer(cb, z->image, VK_IMAGE_LAYOUT_GENERAL, s->zbuf, 1, &zc);
    VkImageCopy mc = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {rw, rh, 1}};
    vkCmdCopyImage(cb, mv, VK_IMAGE_LAYOUT_GENERAL, s->mv.img, VK_IMAGE_LAYOUT_GENERAL, 1, &mc);
    full_barrier(cb);
    VkBufferImageCopy zd = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {rw, rh, 1}};
    vkCmdCopyBufferToImage(cb, s->zbuf, s->depth.img, VK_IMAGE_LAYOUT_GENERAL, 1, &zd);
    full_barrier(cb);
    FgFrame *f = &s->f;
    memset(f, 0, sizeof *f);
    f->depth = s->depth.img, f->depth_view = s->depth.view, f->depth_format = s->depth.fmt, f->depth_usage = s->depth.usage;
    f->mv = s->mv.img, f->mv_view = s->mv.view, f->mv_format = s->mv.fmt, f->mv_usage = s->mv.usage;
    f->iw = iw, f->ih = ih, f->rw = rw, f->rh = rh;
    f->mv_scale[0] = 1.0f / (float)rw, f->mv_scale[1] = 1.0f / (float)rh;
    f->jx = jx, f->jy = jy;
    f->reset = reset != 0, f->depth_inv = depth_inv != 0;
    fg_camera_derive(W.cam ? W.cur : NULL, W.prev_ok ? W.prev : NULL, f->depth_inv, &f->cam);
    f->hudless_why = "not taken yet";
    W.scene = 1;
    return 1;
}

void vk_fg_inputs_aa_draw(const FgSrc *t) {
    if (!vk_fg_inputs_on()) return;
    if (!t) {
        W.aa_hdr = 1;
        return;
    }
    W.aa = *t, W.aa_seen = 1;
}

int vk_fg_inputs_hud_wanted(const FgSrc *t, int copied) {
    if (!vk_fg_inputs_on() || !W.scene || !W.aa_seen || W.hud_done || W.aa_hdr || !t || !t->image) return 0;
    // the HUD's pass draws over the AA pass's target; with fxaa = 0 the AA draw was skipped and zaaa_pass just copied
    // the picture into this pass's target instead
    return copied || (t->image == W.aa.image && t->level == W.aa.level && t->layer == W.aa.layer);
}

int vk_fg_inputs_hudless_now(VkCommandBuffer cb, const FgSrc *t) {
    if (!vk_fg_inputs_on() || !W.scene || W.hud_done || !t || !t->image) return 0;
    struct Slot *s = &S[W.ws];
    if (t->format != VK_FORMAT_R8G8B8A8_UNORM) {   // Z-A's picture targets; another format would need its own copy
        if (!W.logged_hud_fmt++) rt_log("fg inputs: the picture under the HUD is format %d, not RGBA8: no HUD-less picture", (int)t->format);
        s->f.hudless_why = "the picture under the HUD is not RGBA8";
        W.hud_done = 1;
        return 0;
    }
    if (!ensure_img(&s->hud, t->width, t->height, VK_FORMAT_R8G8B8A8_UNORM, USE_RW | VK_IMAGE_USAGE_STORAGE_BIT)) {
        s->f.hudless_why = "its image could not be made";
        W.hud_done = 1;
        return 0;
    }
    full_barrier(cb);
    to_general(cb, &s->hud);
    VkImageCopy cp = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, t->level, t->layer, 1},
                      .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .extent = {t->width, t->height, 1}};
    vkCmdCopyImage(cb, t->image, VK_IMAGE_LAYOUT_GENERAL, s->hud.img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
    full_barrier(cb);
    FgFrame *f = &s->f;
    f->hudless = s->hud.img, f->hudless_view = s->hud.view, f->hudless_format = s->hud.fmt, f->hudless_usage = s->hud.usage;
    f->hw = t->width, f->hh = t->height;
    f->hudless_ok = 1, f->hudless_why = NULL;
    W.hud_done = 1;
    return 1;
}

int vk_fg_inputs_frame_end(void) {
    if (!vk_fg_inputs_on()) {
        update_on();   // from the next frame
        return -1;
    }
    int out = -1;
    W.frames++;
    if (W.scene) {
        FgFrame *f = &S[W.ws].f;
        f->scene = 1;
        if (!f->hudless_ok && f->hudless_why && !strcmp(f->hudless_why, "not taken yet"))
            f->hudless_why = W.aa_hdr ? "the HDR input path (TOTK_DLSS_HDR_INPUT) skips the AA draw"
                             : W.aa_seen ? "no pass after the AA draw drew into its target"
                                         : "the game's AA draw was not seen this frame";
        W.scenes++, W.huds += f->hudless_ok;
        out = W.ws;
        W.ws = (W.ws + 1) % FG_SLOTS;
    }
    if (W.frames == 600 || W.frames % 18000 == 0)
        rt_log("fg inputs: %llu frames, %llu with the scene's inputs, %llu with a HUD-less picture",
               (unsigned long long)W.frames, (unsigned long long)W.scenes, (unsigned long long)W.huds);
    W.scene = W.hud_done = W.aa_seen = W.aa_hdr = W.cam = W.prev_ok = 0;
    update_on();
    return out;
}

// ---------------------------------------------------------------- the present

const FgFrame *vk_fg_inputs_current(void) { return P.have ? &P.cur : NULL; }

static int window_reason(int bit, const char *why) {
    if (!(P.said & (1u << bit))) {
        P.said |= 1u << bit;
        rt_log("fg inputs: no HUD-less picture in the window's encoding while %s", why);
    }
    P.cur.window_why = why;
    return 0;
}

static int blit_format_ok(VkFormat f) {
    VkFormatProperties fp;
    vkGetPhysicalDeviceFormatProperties(vk_ctx()->phys, f, &fp);
    return (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT) != 0;
}

static void blit(VkCommandBuffer cb, VkImage src, const int rect[4], VkImage dst, VkImageLayout dl, const int to[4]) {
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .srcOffsets = {{rect[0], rect[1], 0}, {rect[0] + rect[2], rect[1] + rect[3], 1}},
                     .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                     .dstOffsets = {{to[0], to[1], 0}, {to[0] + to[2], to[1] + to[3], 1}}};
    vkCmdBlitImage(cb, src, VK_IMAGE_LAYOUT_GENERAL, dst, dl, 1, &b, VK_FILTER_LINEAR);   // as the present's blit
}

// The window-encoded copy: the HUD-less picture through the same crop, bars and scale as the frame (gfx_present.c
// present_image's blit), when that blit is all the present did to the frame.
static int window_copy(VkCommandBuffer cb, uint32_t sw, uint32_t sh, const int rect[4], const int to[4], VkExtent2D ext,
                       VkFormat sc_fmt, int graded, int fsr) {
    FgFrame *f = &P.cur;
    if (!f->hudless_ok) return window_reason(0, "the frame has no HUD-less picture");
    if (graded) return window_reason(1, "the colour adjustment or HDR10 changes the picture at the present");
    if (fsr) return window_reason(2, "FSR 1 scales the picture at the present");
    if (f->hw != sw || f->hh != sh) return window_reason(3, "the HUD-less picture is not the size of the present's source");
    static int fmt_ok = -1;
    static VkFormat fmt_seen;
    if (fmt_ok < 0 || fmt_seen != sc_fmt) fmt_seen = sc_fmt, fmt_ok = blit_format_ok(sc_fmt);
    if (!fmt_ok) return window_reason(4, "the swapchain's format takes no blit into an image of its own");
    Img *w = &P.win[P.wi];
    if (!ensure_img(w, ext.width, ext.height, sc_fmt, USE_RW | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT))
        return window_reason(5, "its image could not be made");
    P.wi ^= 1;
    full_barrier(cb);   // the replay's copy (an earlier submission) and the last read of this image are done
    to_general(cb, w);
    if (to[2] != (int)ext.width || to[3] != (int)ext.height) {   // the bars the frame has
        VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
        VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cb, w->img, VK_IMAGE_LAYOUT_GENERAL, &black, 1, &all);
        full_barrier(cb);
    }
    blit(cb, f->hudless, rect, w->img, VK_IMAGE_LAYOUT_GENERAL, to);
    full_barrier(cb);
    f->window = w->img, f->window_view = w->view, f->window_format = w->fmt, f->window_usage = w->usage;
    f->ow = ext.width, f->oh = ext.height;
    f->window_ok = 1, f->window_why = NULL;
    return 1;
}

static int dump_buf(int k, VkDeviceSize size) {
    VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                             .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO,
                                  .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
    if (vmaCreateBuffer(vk_ctx()->vma, &bi, &ai, &P.db[k], &P.dm[k], NULL) != VK_SUCCESS) {
        P.db[k] = VK_NULL_HANDLE;
        return 0;
    }
    P.ds[k] = size;
    return 1;
}

static void dump_record(VkCommandBuffer cb) {
    const FgFrame *f = &P.cur;
    VkImage img[4] = {f->depth, f->mv, f->hudless_ok ? f->hudless : VK_NULL_HANDLE, f->window_ok ? f->window : VK_NULL_HANDLE};
    uint32_t w[4] = {f->rw, f->rw, f->hw, f->ow}, h[4] = {f->rh, f->rh, f->hh, f->oh};
    full_barrier(cb);
    for (int k = 0; k < 4; k++) {
        if (!img[k] || !dump_buf(k, (VkDeviceSize)w[k] * h[k] * 4)) continue;
        VkBufferImageCopy bc = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {w[k], h[k], 1}};
        vkCmdCopyImageToBuffer(cb, img[k], VK_IMAGE_LAYOUT_GENERAL, P.db[k], 1, &bc);
    }
    full_barrier(cb);
    P.dumpf = *f;
    P.dump_pending = 1;
}

void vk_fg_inputs_present(VkCommandBuffer cb, VkImage dst, uint32_t sw, uint32_t sh, const int rect[4], const int to[4],
                          VkExtent2D ext, VkFormat sc_fmt, int graded, int fsr) {
    if (P.slot < 0 && !vk_fg_inputs_on()) return;
    P.have = 1;
    if (P.slot < 0) {   // no scene this frame
        memset(&P.cur, 0, sizeof P.cur);
        P.cur.frame = P.frame;
        return;
    }
    P.cur = S[P.slot].f;
    P.cur.frame = P.frame;
    P.cur.window_ok = 0, P.cur.window_why = NULL;
    window_copy(cb, sw, sh, rect, to, ext, sc_fmt, graded, fsr);
    static int show = -1;
    if (show < 0) show = rt_knob("FG_INPUTS_SHOW", "0");
    if (show && P.cur.hudless_ok) {   // test: the HUD-less picture over the frame, where the frame went
        VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                               .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
                               .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                               .dstStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT,
                               .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT};
        VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
        vkCmdPipelineBarrier2(cb, &di);
        blit(cb, P.cur.hudless, rect, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, to);
        vkCmdPipelineBarrier2(cb, &di);
    }
    if (P.dump_at == -2) {
        const char *d = cfg_get("TOTK_FG_INPUTS_DUMP");
        P.dump_at = d && *d ? atoll(d) : -1;
    }
    if (P.dump_at >= 0 && !P.dumped && !P.dump_pending && P.frame >= (uint64_t)P.dump_at) dump_record(cb);
}

// ---- the dump's files
static void write_raw(const char *path, const void *p, size_t n) {
    FILE *fp = fopen(path, "wb");
    if (fp) fwrite(p, 1, n, fp), fclose(fp);
}

static void print_m(FILE *fp, const char *name, const float *m) {
    fprintf(fp, "%s", name);
    for (int k = 0; k < 16; k++) fprintf(fp, " %.9g", m[k]);
    fprintf(fp, "\n");
}

// The last present recorded the dump's copies and was submitted since: once the queue is idle they are done.
static void dump_finish(void) {
    P.dump_pending = 0, P.dumped = 1;
    const VkCtx *c = vk_ctx();
    vk_queue_lock();
    int ok = vkQueueWaitIdle(c->gfx_queue) == VK_SUCCESS;
    vk_queue_unlock();
    const FgFrame *f = &P.dumpf;
    const char *dir = cfg_get("TOTK_FG_INPUTS_DIR");
    if (!dir || !*dir) dir = ".";
    char path[700];
    unsigned long long fr = (unsigned long long)f->frame;
    for (int k = 0; ok && k < 4; k++) {
        if (!P.db[k]) continue;
        void *p = NULL;
        vmaMapMemory(c->vma, P.dm[k], &p);
        vmaInvalidateAllocation(c->vma, P.dm[k], 0, VK_WHOLE_SIZE);
        uint8_t *b = p;
        if (k == 0) snprintf(path, sizeof path, "%s/fg_%llu_depth.f32", dir, fr), write_raw(path, b, P.ds[k]);
        if (k == 1) snprintf(path, sizeof path, "%s/fg_%llu_mv.f16", dir, fr), write_raw(path, b, P.ds[k]);
        if (k >= 2) {
            uint32_t w = k == 2 ? f->hw : f->ow, h = k == 2 ? f->hh : f->oh;
            VkFormat fmt = k == 2 ? f->hudless_format : f->window_format;
            int bgra = fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB;
            for (size_t i = 0; i < (size_t)w * h * 4; i += 4) {   // the PNG as the screen shows it: RGB, opaque
                if (bgra) {
                    uint8_t t = b[i];
                    b[i] = b[i + 2], b[i + 2] = t;
                }
                b[i + 3] = 255;
            }
            snprintf(path, sizeof path, "%s/fg_%llu_%s.png", dir, fr, k == 2 ? "hudless" : "window");
            rt_write_png(path, b, w, h);
        }
        vmaUnmapMemory(c->vma, P.dm[k]);
    }
    for (int k = 0; k < 4; k++) {
        if (P.db[k]) vmaDestroyBuffer(c->vma, P.db[k], P.dm[k]);   // the fence was waited for: no GPU use left
        P.db[k] = VK_NULL_HANDLE, P.ds[k] = 0;
    }
    if (!ok) {
        rt_log("fg inputs: the dump of frame %llu failed waiting for its present", fr);
        return;
    }
    snprintf(path, sizeof path, "%s/fg_%llu_meta.txt", dir, fr);
    FILE *fp = fopen(path, "w");
    if (fp) {
        const FgCamera *k = &f->cam;
        fprintf(fp, "frame %llu\nimages %u %u drawn %u %u (depth f32 and mv RG16F rows of %u)\n", fr, f->iw, f->ih, f->rw,
                f->rh, f->rw);
        fprintf(fp, "jitter %.6f %.6f\nmv_scale %.9g %.9g\nreset %d\ndepth_inverted %d\n", f->jx, f->jy, f->mv_scale[0],
                f->mv_scale[1], f->reset, f->depth_inv);
        fprintf(fp, "hudless %d %ux%u %s\nwindow %d %ux%u format %d %s\n", f->hudless_ok, f->hw, f->hh,
                f->hudless_why ? f->hudless_why : "", f->window_ok, f->ow, f->oh, (int)f->window_format,
                f->window_why ? f->window_why : "");
        fprintf(fp, "camera %d prev %d proj %d\nnear %.6g far %.6g far_infinite %d fov_y_deg %.4f aspect %.6f centre %.6g %.6g\n",
                k->ok, k->prev_ok, k->proj_ok, k->near_z, k->far_z, k->far_inf, k->fov_y * 57.2957795, k->aspect, k->cx, k->cy);
        fprintf(fp, "pos %.6g %.6g %.6g\nright %.6g %.6g %.6g\nup %.6g %.6g %.6g\nforward %.6g %.6g %.6g\n", k->pos[0],
                k->pos[1], k->pos[2], k->right[0], k->right[1], k->right[2], k->up[0], k->up[1], k->up[2], k->fwd[0],
                k->fwd[1], k->fwd[2]);
        fprintf(fp, "# matrices column-major, clip = M x position\n");
        print_m(fp, "cur_vp", k->cur), print_m(fp, "prev_vp", k->prev), print_m(fp, "proj", k->proj);
        print_m(fp, "view", k->view), print_m(fp, "clip_to_prev", k->clip_to_prev), print_m(fp, "prev_to_clip", k->prev_to_clip);
        fclose(fp);
    }
    rt_log("fg inputs: frame %llu dumped to %s (fg_%llu_*)", fr, dir, fr);
}

void vk_fg_inputs_present_slot(int slot, uint64_t frame) {
    if (P.dump_pending) dump_finish();
    P.slot = slot >= 0 && slot < FG_SLOTS ? slot : -1;
    P.frame = frame, P.have = 0;
}
