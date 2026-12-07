// Transform feedback of the Vulkan op-stream replay (VK_EXT_transform_feedback). vk_exec.c calls vk_exec_op_xfb for
// OP_XFB_BIND, OP_XFB_STATE and OP_XFB_DRAW (nvn_api_cmd.c records them); vk_exec_draw.c prepare_draw calls
// vk_exec_xfb_stop before it binds anything and vk_exec_xfb_draw once the draw's state is bound.
//
// Pokémon Legends: Z-A skins its characters with vertex-only programs drawn under rasterizer discard: they write the
// skinned position and two packed vectors into up to three capture buffers, and the character draws read those as
// vertex streams (seedds/nxnative docs/reference/rendering.md, "Transform feedback captured by a vertex entry point").
// Without the capture the characters are drawn from whatever the buffers held, usually nothing.
//
// NVN keeps the capture on between Begin/Resume and End/Pause and lets any number of draws and pipeline changes
// happen in between. Vulkan does not allow vkCmdBindPipeline or vkCmdBindTransformFeedbackBuffersEXT while transform
// feedback is active, and the capture must end inside the render pass instance it began in. So the replay captures
// per draw: a draw whose vertex shader declares Xfb (gfx_shader_xfb) while NVN's capture is on binds the capture
// buffers, begins, draws, and the next prepare_draw, the end of the pass or the next transform feedback op ends it.
// The end writes the byte counters into the game's control buffer, and every later begin of the same capture resumes
// from them. Vulkan's counter buffers are made for exactly this pause and resume inside a pass: no barrier is needed
// between an end and the begin that reads its counters.
//
// The control buffer is NVN's opaque 32-byte block. The replay keeps buffer i's byte counter as a u32 at +4 i, as
// nxnative does; nothing on the CPU reads it. Begin starts every buffer at 0 (no counters read); End and Pause leave
// the counters where the last capturing draw put them; Resume continues from them. DrawTransformFeedback draws
// buffer 0's counter divided by the stride of buffer 0 of the last capture (vkCmdDrawIndirectByteCountEXT).
//
// Captured bytes stay on the GPU: they land in the pool's buffer (its VRAM mirror when the pool has one) where the
// character draws read them. TOTK_XFB_WRITEBACK=1 also copies them back to guest memory at the end of the submission
// (vk_mem_gpu_wrote), for checking them from the CPU side.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "host.h"
#include "nvn_api.h"
#include "vk.h"
#include "vk_exec.h"
#include "vk_rec.h"

enum { W_EXT, W_NOCAP, W_BUF, W_ALIGN, W_CONTROL, W_DRAW, W_COUNT };

static void warn_once(int key, const char *fmt, ...) {
    static volatile int32_t seen[W_COUNT];
    if (__atomic_exchange_n(&seen[key], 1, __ATOMIC_RELAXED)) return;
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    rt_log("vk: transform feedback: %s (logged once)", msg);
}

static PFN_vkCmdBindTransformFeedbackBuffersEXT fn_bind;
static PFN_vkCmdBeginTransformFeedbackEXT fn_begin;
static PFN_vkCmdEndTransformFeedbackEXT fn_end;
static PFN_vkCmdDrawIndirectByteCountEXT fn_draw;
static int fns;   // 0 not looked up, 1 ready, -1 the device has no transform feedback

static int load_fns(void) {
    if (fns) return fns > 0;
    VkCtx *c = vk_ctx();
    fns = -1;
    if (!c || !c->has_transform_feedback) {
        warn_once(W_EXT, "the device has no VK_EXT_transform_feedback: captures are skipped, characters stay unskinned");
        return 0;
    }
    fn_bind = (PFN_vkCmdBindTransformFeedbackBuffersEXT)vkGetDeviceProcAddr(c->device, "vkCmdBindTransformFeedbackBuffersEXT");
    fn_begin = (PFN_vkCmdBeginTransformFeedbackEXT)vkGetDeviceProcAddr(c->device, "vkCmdBeginTransformFeedbackEXT");
    fn_end = (PFN_vkCmdEndTransformFeedbackEXT)vkGetDeviceProcAddr(c->device, "vkCmdEndTransformFeedbackEXT");
    fn_draw = (PFN_vkCmdDrawIndirectByteCountEXT)vkGetDeviceProcAddr(c->device, "vkCmdDrawIndirectByteCountEXT");
    if (!fn_bind || !fn_begin || !fn_end || !fn_draw) {
        warn_once(W_EXT, "VK_EXT_transform_feedback commands are missing: captures are skipped");
        return 0;
    }
    fns = 1;
    return 1;
}

// The capture begun in the open pass: its counter slots (control + 4 i) and the bound ranges, for the end.
static struct {
    uint32_t n;                 // counters 0..n-1 (buffers up to the last one the shader writes)
    VkBuffer cb[4];
    VkDeviceSize co[4];
    VkMemSpan ctl;              // the control buffer's first 16 bytes
    VkMemSpan sp[4];            // the bound capture ranges (writeback)
    VkDeviceSize sz[4];
    uint32_t used;              // bit i: buffer i bound
} C;
static int writeback = -1;

static int resolve_control(VkExec *ex, VkMemSpan *ctl) {
    if (!ex->xfb_control || ex->xfb_control % 4 || !vk_mem_resolve(ex->xfb_control, 16, ctl) || ctl->avail < 16 ||
        ctl->offset % 4) {
        warn_once(W_CONTROL, "control buffer %#llx is not backed or not aligned: captures are skipped",
                  (unsigned long long)ex->xfb_control);
        return 0;
    }
    VK_MEM_USE(*ctl);
    return 1;
}

void vk_exec_xfb_stop(VkExec *ex) {
    if (!ex->xfb_begun) return;
    rec_xfb(2, (void *)fn_end, ex->cb, 0, C.n, C.cb, C.co, NULL, 0);
    ex->recorded++;
    ex->xfb_begun = 0;
    ex->xfb_resume = 1;   // later draws of this capture continue from the counters just written
    vk_mem_gpu_wrote(&C.ctl, 16);
    if (writeback < 0) writeback = RT_KNOB_ON(rt_knob("XFB_WRITEBACK", "0"));
    if (writeback)
        for (int i = 0; i < 4; i++)
            if (C.used >> i & 1) vk_mem_gpu_wrote(&C.sp[i], C.sz[i]);
}

void vk_exec_xfb_draw(VkExec *ex, const GfxShader *vs) {
    if (!ex->xfb_on || !vs) return;
    uint32_t stride[4];
    if (!gfx_shader_xfb(vs, stride)) {
        warn_once(W_NOCAP, "a draw while capture is on has a vertex shader without Xfb outputs: drawn without capture");
        return;
    }
    if (!load_fns()) return;
    VkMemSpan ctl;
    if (!resolve_control(ex, &ctl)) return;
    memset(&C, 0, sizeof C);
    C.ctl = ctl;
    for (uint32_t i = 0; i < 4; i++) {
        if (!stride[i]) continue;
        const NVNbufferRange *r = &ex->xfb_buf[i];
        VkMemSpan sp;
        if (!r->address || !r->size || !vk_mem_resolve(r->address, 1, &sp)) {
            warn_once(W_BUF, "capture buffer %u (%#llx, %llu bytes) is not bound or not backed: draw captured without it",
                      i, (unsigned long long)r->address, (unsigned long long)r->size);
            continue;
        }
        if (sp.offset % 4) {
            warn_once(W_ALIGN, "capture buffer %u at %#llx is not 4-byte aligned: draw captured without it", i,
                      (unsigned long long)r->address);
            continue;
        }
        VkDeviceSize size = r->size < sp.avail ? r->size : sp.avail;
        size &= ~(VkDeviceSize)3;
        if (!size) continue;
        if (rt_trace & RT_TRACE_GFX) {   // the first capture ranges, to match them with the buffers later work reads
            static uint64_t seen[16];
            static int nseen;
            int k = 0;
            while (k < nseen && seen[k] != r->address) k++;
            if (k == nseen && nseen < 16) {
                seen[nseen++] = r->address;
                rt_log("vk: transform feedback buffer %u at %#llx, %llu bytes, stride %u", i,
                       (unsigned long long)r->address, (unsigned long long)r->size, stride[i]);
            }
        }
        VK_MEM_USE(sp);
        rec_xfb(0, (void *)fn_bind, ex->cb, i, 1, &sp.buffer, &sp.offset, &size, 0);
        ex->recorded++;
        vk_mem_count(sp.cls, VK_MUSE_GPU_WRITE, size);
        C.used |= 1u << i;
        C.sp[i] = sp, C.sz[i] = size;
        C.n = i + 1;
    }
    if (!C.used) return;
    for (uint32_t i = 0; i < C.n; i++)   // a buffer the shader does not write gets no counter
        C.cb[i] = C.used >> i & 1 ? ctl.buffer : VK_NULL_HANDLE, C.co[i] = ctl.offset + 4 * i;
    // a fresh Begin starts every buffer at 0; a Resume, or a later draw of the same capture, reads the counters
    rec_xfb(1, (void *)fn_begin, ex->cb, 0, ex->xfb_resume ? C.n : 0, C.cb, C.co, NULL, 0);
    ex->recorded++;
    ex->xfb_begun = 1;
    ex->xfb_stride0 = stride[0];
}

void vk_exec_op_xfb(VkExec *ex, uint32_t op, const void *payload) {
    vk_exec_xfb_stop(ex);
    switch (op) {
    case OP_XFB_BIND: {
        const p_xfb_bind *p = payload;
        for (int i = 0; i < p->n && p->first + i < 4; i++)
            if (p->first + i >= 0) ex->xfb_buf[p->first + i] = p->r[i];
        break;
    }
    case OP_XFB_STATE: {
        const p_xfb_state *p = payload;
        ex->xfb_control = p->control;
        switch (p->action) {
        case XFB_BEGIN: ex->xfb_on = 1, ex->xfb_resume = 0; break;
        case XFB_RESUME: ex->xfb_on = 1, ex->xfb_resume = 1; break;
        default: ex->xfb_on = 0; break;   // End, Pause: the counters stay where the last draw left them
        }
        break;
    }
    case OP_XFB_DRAW: {
        const p_xfb_draw *p = payload;
        if (!load_fns()) return;
        uint32_t stride = ex->xfb_stride0;
        if (!stride) return warn_once(W_DRAW, "DrawTransformFeedback before any capture with a buffer 0 stride: skipped");
        uint64_t keep = ex->xfb_control;
        ex->xfb_control = p->control;
        VkMemSpan ctl;
        int ok = resolve_control(ex, &ctl);
        ex->xfb_control = keep;
        if (!ok) return;
        // the counter was written by an End earlier in this command buffer, maybe in this pass: the indirect read
        // needs it visible, so the pass ends at a full barrier and prepare_draw opens the next one
        vk_exec_barrier(ex);
        if (!vk_exec_draw_prepare(ex, p->prim)) return;
        rec_xfb(3, (void *)fn_draw, ex->cb, 0, 1, &ctl.buffer, &ctl.offset, NULL, stride);
        ex->recorded++;
        vk_exec_frame.draws++;
        break;
    }
    default: break;
    }
}
