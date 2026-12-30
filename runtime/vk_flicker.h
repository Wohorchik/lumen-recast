// TOTK_FLICKER_LOG: the argument words of every indirect draw, read back without waiting, to log a draw that the GPU left
// with nothing to draw (or that was not recorded at all) for exactly one frame. vk_flicker.c.
#ifndef RT_VK_FLICKER_H
#define RT_VK_FLICKER_H
#include "vk.h"
#include "vk_exec.h"

// One indirect draw just recorded. args / off: the Vulkan buffer range the draw reads (5 words, or 4 for an arrays draw);
// cnt: the count buffer of a multi-draw (VK_NULL_HANDLE: none) and `sub` the draw's index in it.
typedef struct {
    int kind;            // 0 indexed, 1 arrays, 2 indexed with a count buffer
    int prim;
    uint64_t ind, ibuf;  // guest addresses of the argument record and the index buffer (0: arrays)
    uint64_t vs, fs;     // shader hashes (fs 0: depth only)
    VkBuffer args, cnt;
    VkDeviceSize off, cnt_off;
    uint32_t sub, ord;
} VkFlickerDraw;

int vk_flicker_on(void);
void vk_flicker_draw(const VkFlickerDraw *d);
void vk_flicker_pass_end(VkExec *ex);     // after vkCmdEndRendering: copies the arguments of the pass's draws
void vk_flicker_submit_end(VkExec *ex);   // the end of a submission's recording: hands the copies to the completion thread
#endif
