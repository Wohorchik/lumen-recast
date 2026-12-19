// Frame generation inputs (vk_fg_inputs.c): what a frame generator (DLSS-G through Streamline, FSR 3's frame
// interpolation) takes for each rendered frame, gathered in one place so both use the same copies. Behind
// TOTK_FG_INPUTS (lumen.ini fg_inputs, default 0): off, nothing is created, copied or recorded, and every call below
// returns at once. On, it only copies: the picture on screen does not change (TOTK_FG_INPUTS_SHOW is the one
// exception, a test). No frame generator uses it yet (roadmap 4.2 and 4.4 do).
//
// Per rendered frame, in a ring of FG_SLOTS so the present of one frame reads its own copies while the replay writes
// the next:
//  - depth: the scene depth at DLSS's evaluation (vk_dlaa.c evaluate_c), depth aspect only, as R32_SFLOAT (Z-A's depth is
//    D32_SFLOAT_S8_UINT, which Streamline may not copy as is); the drawn rectangle rw x rh at the top left;
//  - motion vectors: the same RG16F DLSS read (render pixels, this frame's position to the last's), copied;
//  - camera: this and last frame's view-projection from mv_pass, with the projection, near, far and field of view
//    split out of it (fg_camera.h: Z-A has no separate projection matrix); the jitter and the reset flag;
//  - HUD-less picture: the game's picture after its anti-aliasing pass and before the HUD is drawn over it (vk_dlaa.c
//    zaaa_pass and evaluate_c), RGBA8 at the game's picture size, and at the present a copy taken through the same
//    crop, letterbox and scale as the frame itself into an image of the swapchain's size and format, so its bytes
//    match the backbuffer's under the HUD (PokiNative 644a017: a HUD-less picture in another encoding doubles it).
// A frame with no DLSS evaluation (loading screens, menus over a black scene, cutscenes the game draws without the
// 3D pass) has none of these: vk_fg_inputs_current() then reports scene 0, the frame a generator must pause for
// (KarPur 352e8ea: DLSS-G switched off for such frames and on again when the scene is back).
//
// Needs DLAA or a DLSS mode on (the motion vectors exist only then). Not covered yet, each logged once and reported
// through hudless_why / window_why: the HDR input path (TOTK_DLSS_HDR_INPUT), the HDR10 swapchain, the colour
// adjustment (TOTK_COLOR_*) and FSR 1 at the present (their output is not reproduced for the HUD-less copy).
//
// TOTK_FG_INPUTS_DUMP=<frame>: the first frame with a scene from that present on is written to TOTK_FG_INPUTS_DIR
// (default the working folder): fg_<frame>_depth.f32, _mv.f16, _hudless.png, _window.png and _meta.txt
// (tools/fg_inputs_view.py turns the raw files into pictures). TOTK_FG_INPUTS_SHOW=1 (test): the HUD-less picture is
// shown in place of the frame, so a missing or doubled HUD can be seen at a glance.
#pragma once
#include "vk.h"
#include "fg_camera.h"

#define FG_SLOTS 3

// An image of the replay (a render target or a work image of vk_dlaa.c) the calls below copy from, in GENERAL.
typedef struct {
    VkImage image;
    VkFormat format;
    uint32_t level, layer, width, height;
} FgSrc;

typedef struct {
    uint64_t frame;              // the present's frame number (gfx_counters.frames)
    int scene;                   // 0: no scene this frame (a generator pauses); nothing below is valid then
    // depth and motion vectors: images of iw x ih, the scene drawn in the top-left rw x rh
    VkImage depth, mv;
    VkImageView depth_view, mv_view;
    VkFormat depth_format, mv_format;        // R32_SFLOAT, R16G16_SFLOAT
    VkImageUsageFlags depth_usage, mv_usage;
    uint32_t iw, ih, rw, rh;
    float mv_scale[2];           // a vector (render pixels) times this is a fraction of the screen: 1/rw, 1/rh
    float jx, jy;                // the jitter the scene was drawn with, render pixels (x right, y down)
    int reset;                   // DLSS started a new history this frame (a cut, a size change, no camera)
    int depth_inv;               // reversed depth (Z-A: 1 at the near plane)
    FgCamera cam;                // cam.ok 0: no camera this frame
    // HUD-less picture at the game's size (what the present's source holds, minus the HUD)
    int hudless_ok;
    const char *hudless_why;     // why not, when !hudless_ok
    VkImage hudless;
    VkImageView hudless_view;
    VkFormat hudless_format;
    VkImageUsageFlags hudless_usage;
    uint32_t hw, hh;
    // ... and in the backbuffer's encoding: swapchain size and format, the picture at the same place as the frame's
    // (filled by vk_fg_inputs_present; valid for the present that filled it)
    int window_ok;
    const char *window_why;
    VkImage window;
    VkImageView window_view;
    VkFormat window_format;
    VkImageUsageFlags window_usage;
    uint32_t ow, oh;
} FgFrame;

int vk_fg_inputs_on(void);   // TOTK_FG_INPUTS, read once

// ---- the replay (vk_dlaa.c), recorded into the replay's command buffer cb (vk_rec.h routes it)
// mv_pass: this frame's view-projection and last frame's (row-major, clip = M x position; prev NULL: no history)
void vk_fg_inputs_camera(const double cur[16], const double prev[16]);
// evaluate_c, after DLSS's evaluation: copies the depth (z, depth aspect) and the motion vectors (mv, w x h, the scene
// in rw x rh) into this frame's slot; 1 when it recorded them
int vk_fg_inputs_scene(VkCommandBuffer cb, const FgSrc *z, VkImage mv, uint32_t w, uint32_t h, uint32_t rw, uint32_t rh,
                        float jx, float jy, int reset, int depth_inv);
// vk_dlaa_skip_draw: the game's anti-aliasing draw (ZA_AA_FS) in a pass whose colour target is t (NULL: skipped
// because the HDR input path replaces it: no HUD-less picture this frame)
void vk_fg_inputs_aa_draw(const FgSrc *t);
// zaaa_pass, at the start of each RGBA8 pass of the scene's size, after its fxaa = 0 copy (copied: that copy went into
// t): 1 when t is to be taken as the HUD-less picture now. That is the first such pass after the AA draw that draws
// into the AA draw's target (or got its copy), once DLSS ran this frame: the HUD's pass, whose target at its start
// holds the anti-aliased picture without the HUD. The caller then ends the open barriers and calls ..._hudless_now.
int vk_fg_inputs_hud_wanted(const FgSrc *t, int copied);
// Copies t as this frame's HUD-less picture (zaaa_pass above; evaluate_c in Z-A's DLSS upscale path, where DLSS's
// picture was just written into t and the HUD is drawn over it next). 1 when it recorded the copy.
int vk_fg_inputs_hudless_now(VkCommandBuffer cb, const FgSrc *t);
// vk_backend.c, at the present (before vk_dlaa_frame): ends the frame; the slot to hand the present, -1 for no scene
int vk_fg_inputs_frame_end(void);

// ---- the present thread (vk_backend.c present_main, gfx_present.c present_image)
// Before vk_present_blit: the frame it presents. A dump the last present recorded is written here, after the queue
// went idle (one wait, on the dump's frame only).
void vk_fg_inputs_present_slot(int slot, uint64_t frame);
// In the present's command buffer, after the frame's blit into dst (TRANSFER_DST_OPTIMAL, left so) and before the
// menu overlay: src the present's source (sw x sh), rect its crop {x, y, w, h}, to where it went in the swapchain
// image (ext x ext, format sc_fmt); graded / fsr: the colour adjustment or HDR encode, FSR 1, ran on it
void vk_fg_inputs_present(VkCommandBuffer cb, VkImage dst, uint32_t sw, uint32_t sh, const int rect[4], const int to[4],
                          VkExtent2D ext, VkFormat sc_fmt, int graded, int fsr);
// The inputs of the frame being presented, from vk_fg_inputs_present to the end of that present (present thread);
// NULL with TOTK_FG_INPUTS off
const FgFrame *vk_fg_inputs_current(void);
