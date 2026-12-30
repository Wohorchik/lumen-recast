// TOTK_FLICKER_LOG=1 (off by default): an object missing for one frame may be a GPU-culled indirect draw that got 0
// indices or 0 instances for that frame. After each render pass the argument words of its indirect draws are copied to
// host memory (arguments are written outside passes, so they are still what the draws read), and the completion thread
// compares each draw with its own earlier frames (flicker_blip.h). The replay never waits for any of it.
// What it adds to the GPU work while on: one barrier and one 16- or 20-byte copy per indirect draw, after the pass.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "flicker_blip.h"
#include "host.h"
#include "nvn_api.h"
#include "platform/platform.h"
#include "vk_flicker.h"

extern uint64_t vk_exec_log_frame;   // vk_exec.c: the present number

#define FL_BATCH 512u
#define FL_ENTRY 24u      // readback bytes per draw: 5 argument words, then the multi-draw's count
// Culling at the screen's edge gives such frames too: a budget per FL_WINDOW frames, not a total, so that a long session
// does not use the lines up before the rare frame comes.
#define FL_WINDOW 1800u       // frames
#define FL_ZERO_LINES 200     // per window
#define FL_ABSENT_LINES 50
#define FL_ALL_LINES 100000   // per run, about 30 MB

typedef struct { VkFlickerDraw d; FbSample s; } FlEntry;
typedef struct FlBatch {
    struct FlBatch *next;
    VkBuffer buf;
    VmaAllocation alloc;
    const uint8_t *map;
    uint32_t n, copied;   // entries; those whose copy is recorded
    FlEntry e[FL_BATCH];
} FlBatch;

static PlatMutex free_lock = PLAT_MUTEX_INIT;
static FlBatch *free_list;
static FlBatch *first, *cur;   // replay: this submission's batches
static uint64_t unwatched;     // replay: no batch could be made

int vk_flicker_on(void) {
    static int on = -1;
    if (on < 0) on = rt_knob("FLICKER_LOG", "0") == 1;
    return on;
}

static FlBatch *batch_get(void) {
    plat_mutex_lock(&free_lock);
    FlBatch *b = free_list;
    if (b) free_list = b->next;
    plat_mutex_unlock(&free_lock);
    if (!b) {
        b = calloc(1, sizeof *b);
        if (!b) return NULL;
        VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = FL_BATCH * FL_ENTRY,
                                 .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
        VmaAllocationCreateInfo ai = {.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST,
                                      .flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT};
        VmaAllocationInfo info;
        if (vmaCreateBuffer(vk_ctx()->vma, &bi, &ai, &b->buf, &b->alloc, &info) != VK_SUCCESS) { free(b); return NULL; }
        b->map = info.pMappedData;
    }
    b->next = NULL, b->n = b->copied = 0;
    return b;
}

void vk_flicker_draw(const VkFlickerDraw *d) {
    if (!cur || cur->n == FL_BATCH) {
        FlBatch *b = batch_get();
        if (!b) { __atomic_fetch_add(&unwatched, 1, __ATOMIC_RELAXED); return; }
        if (cur) cur->next = b;
        else first = b;
        cur = b;
    }
    FlEntry *e = &cur->e[cur->n++];
    memset(e, 0, sizeof *e);
    e->d = *d;
    e->s.frame = vk_exec_log_frame + 1;   // the present that ends the frame being recorded
    e->s.ns = kern_now_ns();
    e->s.ind = d->ind;
    e->s.ord = d->ord;
    if (!nvn_gpu_only(d->ind)) memcpy(e->s.guest, (const void *)(uintptr_t)d->ind, d->kind == 1 ? 16 : 20);
}

void vk_flicker_pass_end(VkExec *ex) {
    int any = 0;
    for (FlBatch *b = first; b; b = b->next) any |= b->copied < b->n;
    if (!any) return;
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, .srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(ex->cb, &di);
    for (FlBatch *b = first; b; b = b->next)
        for (; b->copied < b->n; b->copied++) {
            const VkFlickerDraw *d = &b->e[b->copied].d;
            VkDeviceSize at = (VkDeviceSize)b->copied * FL_ENTRY;
            VkBufferCopy a = {d->off, at, d->kind == 1 ? 16 : 20};
            vkCmdCopyBuffer(ex->cb, d->args, b->buf, 1, &a);
            if (d->cnt != VK_NULL_HANDLE) {
                VkBufferCopy c = {d->cnt_off, at + 20, 4};
                vkCmdCopyBuffer(ex->cb, d->cnt, b->buf, 1, &c);
            }
        }
}

static const char *const KIND[3] = {"indexed", "arrays", "indexed count"};

static unsigned unwritten;   // completion thread: events over the budget, not logged

static void report(int ev, const FlEntry *e, const FbSample *a, const FbSample *b, const FbSample *c) {
    static uint64_t window;
    static int zero, absent, all;
    if (c->frame / FL_WINDOW != window) window = c->frame / FL_WINDOW, zero = absent = 0;
    if (all >= FL_ALL_LINES || (ev == FB_ZERO ? zero++ >= FL_ZERO_LINES : absent++ >= FL_ABSENT_LINES)) { unwritten++; return; }
    all++;
    const VkFlickerDraw *d = &e->d;
    const FbSample *bad = ev == FB_ZERO ? b : NULL;
    char mid[200];
    if (bad)
        snprintf(mid, sizeof mid, "gpu %u,%u,%u,%u,%u (guest at record %u,%u,%u,%u,%u; args %#llx ordinal %u mono_ns %llu)",
                 bad->args[0], bad->args[1], bad->args[2], bad->args[3], bad->args[4], bad->guest[0], bad->guest[1],
                 bad->guest[2], bad->guest[3], bad->guest[4], (unsigned long long)bad->ind, bad->ord, (unsigned long long)bad->ns);
    else
        snprintf(mid, sizeof mid, "no such draw (mono_ns %llu)", (unsigned long long)c->ns);
    rt_log("flicker: %s frame %llu: %s draw, index %#llx prim %d vs %016llx fs %016llx: before gpu %u,%u,%u,%u,%u; empty: %s; "
           "after gpu %u,%u,%u,%u,%u (args %#llx ordinal %u)",
           ev == FB_ZERO ? "zero" : "absent", (unsigned long long)(ev == FB_ZERO ? b->frame : c->frame - 1), KIND[d->kind],
           (unsigned long long)d->ibuf, d->prim, (unsigned long long)d->vs, (unsigned long long)d->fs,
           (ev == FB_ZERO ? a : b)->args[0], (ev == FB_ZERO ? a : b)->args[1], (ev == FB_ZERO ? a : b)->args[2],
           (ev == FB_ZERO ? a : b)->args[3], (ev == FB_ZERO ? a : b)->args[4], mid, c->args[0], c->args[1], c->args[2],
           c->args[3], c->args[4], (unsigned long long)c->ind, c->ord);
}

// Completion thread, in submit order: the GPU is past these copies.
static void batch_done(void *arg) {
    static FbState *st;
    static uint64_t next_status;
    static unsigned events[3];
    FlBatch *b = arg;
    if (!st && !(st = calloc(1, sizeof *st))) rt_fatal("vk: out of memory (TOTK_FLICKER_LOG)");
    vmaInvalidateAllocation(vk_ctx()->vma, b->alloc, 0, VK_WHOLE_SIZE);
    for (uint32_t i = 0; i < b->n; i++) {
        FlEntry *e = &b->e[i];
        if (e->s.frame >= next_status && e->s.frame != st->frame) {   // a line now and then: the watch is running
            next_status = e->s.frame + FL_WINDOW;
            rt_log("flicker: watching indirect draws: frame %llu, %u in the last one; so far %u zero, %u absent, %u of them "
                   "over the line budget, %llu draws not watched", (unsigned long long)e->s.frame, st->draws, events[FB_ZERO],
                   events[FB_ABSENT], unwritten, (unsigned long long)(st->dropped + __atomic_load_n(&unwatched, __ATOMIC_RELAXED)));
        }
        const uint8_t *m = b->map + (size_t)i * FL_ENTRY;
        memcpy(e->s.args, m, e->d.kind == 1 ? 16 : 20);
        if (e->d.cnt != VK_NULL_HANDLE) {
            uint32_t n;
            memcpy(&n, m + 20, 4);
            if (e->d.sub >= n) e->s.args[0] = e->s.args[1] = 0;   // past the count: not drawn
        }
        FbSample x, y;
        // arrays draws have no index buffer: the argument address names them
        int ev = fb_feed(st, e->d.ibuf, e->d.vs, e->d.fs, &e->s, &x, &y);
        if (ev) events[ev]++, report(ev, e, &x, &y, &e->s);
    }
    plat_mutex_lock(&free_lock);
    b->next = free_list, free_list = b;
    plat_mutex_unlock(&free_lock);
}

void vk_flicker_submit_end(VkExec *ex) {
    if (!first) return;
    vk_flicker_pass_end(ex);
    VkMemoryBarrier2 mb = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2,
                           .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT, .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
                           .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT, .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT};
    VkDependencyInfo di = {.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO, .memoryBarrierCount = 1, .pMemoryBarriers = &mb};
    vkCmdPipelineBarrier2(ex->cb, &di);
    ex->recorded++;
    for (FlBatch *b = first, *next; b; b = next) {
        next = b->next;   // batch_done may run and reuse b at once
        vk_completion_add(ex->fence, batch_done, b);
    }
    first = cur = NULL;
}
