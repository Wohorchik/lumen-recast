// Which frames rendered a render target, and whether a draw into it may be skipped while its shaders or pipeline build
// (vk_exec.c). Plain arithmetic, so that tests/vk_targets_check.c runs it without Vulkan.
//
// The default: a target is per-frame when the previous presented frame rendered it. With two set (skip_two_frames):
// when one of the previous TFR_WINDOW frames did, so that a game alternating between two sets of targets does not stop
// the picture at every new shader (xc2-recomp b77205f, MIT), and only once TFR_ESTABLISHED frames rendered it with no
// longer gap. Without that, what the game makes once over two or three frames lost its later passes and stayed wrong
// until a restart (mkw-recomp 3519e3a, MIT).
#pragma once
#include <stdint.h>

#define TFR_WINDOW 2
#define TFR_ESTABLISHED 4

typedef struct {
    uint64_t last, prev;   // the frame stamps of the last two frames that rendered it, 0: none
    uint32_t run;          // frames that rendered it, none more than TFR_WINDOW after the one before; stops at
                           // TFR_ESTABLISHED + 1
    uint32_t was;          // some run had TFR_ESTABLISHED frames before the current one
} TargetHist;

// Frames of the current run before stamp.
static inline uint32_t target_hist_run_before(const TargetHist *h, uint64_t stamp) {
    return h->run - (h->last == stamp);
}

static inline void target_hist_note(TargetHist *h, uint64_t stamp) {
    if (h->last == stamp) return;
    if (h->run >= TFR_ESTABLISHED) h->was = 1;
    if (stamp - h->last > TFR_WINDOW) h->run = 0;
    h->prev = h->last, h->last = stamp;
    if (h->run <= TFR_ESTABLISHED) h->run++;
}

// The last frame before stamp that rendered it, 0: none.
static inline uint64_t target_hist_before(const TargetHist *h, uint64_t stamp) {
    return h->last == stamp ? h->prev : h->last;
}

static inline int target_hist_recent(const TargetHist *h, uint64_t stamp, int two) {
    uint64_t before = target_hist_before(h, stamp);
    if (!two) return before == stamp - 1;
    return before && before < stamp && stamp - before <= TFR_WINDOW &&
           target_hist_run_before(h, stamp) >= TFR_ESTABLISHED;
}

// 1: the target is still being made, so a recent depth target alone must not let a draw into it be skipped. The
// default: no frame before stamp rendered it. With two: it never had TFR_ESTABLISHED frames.
static inline int target_hist_new(const TargetHist *h, uint64_t stamp, int two) {
    if (!two) return !target_hist_before(h, stamp);
    return !h->was && target_hist_run_before(h, stamp) < TFR_ESTABLISHED;
}
