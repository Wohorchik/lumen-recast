// DLSS Frame Generation through NVIDIA Streamline (vk_slfg.cpp), roadmap 4.2. TOTK_FRAMEGEN (lumen.ini framegen, default
// 0): 1 loads Streamline only (the log says whether DLSS-G is supported here), 2..4 generate: that many presented frames
// per rendered one. Needs the player's own sl.interposer.dll, sl.common.dll, sl.dlss_g.dll, sl.reflex.dll, sl.pcl.dll and
// nvngx_dlssg.dll next to the exe (Streamline 2.x; none of them is shipped); without them everything runs as before.
// Off (0) at start: no library is loaded, nothing is patched, every call below returns at once, and turning it on needs
// a restart. TOTK_FRAMEGEN_PRELOAD=1 loads it anyway. Once loaded, the menu switches it on and off while the game runs:
// while off, DLSS-G's plugin is unloaded and the swapchain rebuilt without it (TOTK_FRAMEGEN_UNLOAD=0: DLSS-G's mode is
// only set off, the plugin and its proxy swapchain stay).
//
// Streamline's standard integration, without relinking: the exe's imports from vulkan-1.dll are pointed at
// sl.interposer.dll, which then sees instance and device creation, the swapchain, the command buffers and the present.
// Design and the faults found on the way: KarPur's vk_slfg.cpp (MIT, Grunttanamo/KarPur); here only its interposer mode.
// Inputs: the frame's copies from vk_fg_inputs.c (depth, motion vectors, camera, the HUD-less picture in the swapchain's
// encoding), which TOTK_FRAMEGEN >= 2 turns on by itself (it needs the DLAA / DLSS path: the motion vectors exist only then).
#pragma once
#include <stdint.h>
#include <vulkan/vulkan.h>

#ifdef __cplusplus
extern "C" {
#endif

int slfg_requested(void);   // TOTK_FRAMEGEN as asked now, 0..4 (vk_fg_inputs.c: >= 2 turns the inputs on)
int slfg_active(void);      // Streamline was loaded and initialised
int slfg_wanted_at_start(void);   // this run tried to load it (framegen or framegen_preload at start)
// Before vkCreateInstance, first of all (vk_device.c): loads and initialises Streamline when asked for (logged)
void slfg_start(void);
// After the device is made: whether DLSS-G is supported here (logged)
void slfg_device_ready(VkPhysicalDevice phys);
void slfg_shutdown(void);   // before the device and instance go
// The present thread, before it acquires the next image: 1 when the setting changed and the swapchain must be destroyed
// (device idle) before slfg_switch() applies it, and made again after; 2 when slfg_switch() only needs the device idle.
int slfg_switch_pending(void);
void slfg_switch(void);

// One frame's inputs, from vk_fg_inputs_current() (gfx_present.c fills it). Column-major float matrices, clip = M x position
// (read as rows they are Streamline's row-major ones). Images in GENERAL.
typedef struct {
    float proj[16], clip_to_prev[16], prev_to_clip[16];
    float pos[3], right[3], up[3], fwd[3];
    float near_z, far_z, fov_y, aspect;
    float jx, jy;                 // the jitter the scene was drawn with, render pixels (x right, y down)
    float mv_scale[2];            // a motion vector (render pixels) times this is a fraction of the screen
    int reset, depth_inv;
    VkImage depth, mv, hudless;   // hudless: the picture before the HUD, at the swapchain's size and in its encoding
    VkImageView depth_view, mv_view, hudless_view;
    VkFormat depth_format, mv_format, hudless_format;
    VkImageUsageFlags depth_usage, mv_usage, hudless_usage;
    uint32_t rw, rh;              // the scene's size (depth and motion vectors, drawn at the top left)
    uint32_t ow, oh;              // the HUD-less picture's size
} SlfgFrame;

// The present thread, in the present's command buffer before it is submitted: a frame token, Reflex's markers up to the
// render submission, the tags (copied now) and the camera constants. f NULL: a frame without inputs (a loading screen, a
// menu, no camera): it still gets its markers, and DLSS-G pauses until inputs are back.
void slfg_frame(VkCommandBuffer cb, const SlfgFrame *f);
// Around vkQueuePresentKHR: Reflex's present markers of that frame (0 start, 1 end)
void slfg_present_mark(int end);
// The frames per second DLSS-G puts on screen (generated ones included), over the last second; 0 without frame generation
float slfg_shown_fps(void);

#ifdef __cplusplus
}
#endif
