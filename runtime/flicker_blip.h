// TOTK_FLICKER_LOG: which indirect draw got nothing to draw for one frame. Pure bookkeeping (no Vulkan), fed in submit
// order with the argument words the GPU read; tests/flicker_blip_check.c. One thread only.
#ifndef RT_FLICKER_BLIP_H
#define RT_FLICKER_BLIP_H
#include <stdint.h>
#include <string.h>

#define FB_SLOTS 32768u   // a power of two
#define FB_PROBE 64u
#define FB_LINES 4        // events one draw reports at most

// One indirect draw of one frame. args: count, instances, first, vertex offset / first instance... as the GPU read them;
// guest: the same words in guest memory when the draw was recorded, before this submission's GPU work ran.
typedef struct { uint64_t frame, ns, ind; uint32_t ord, args[5], guest[5]; } FbSample;

// What names a draw across frames: its index buffer (0: an arrays draw, then the argument address) and its shaders, and
// how many draws with the same three came before it in the frame.
typedef struct {
    uint64_t ibuf, vs, fs, occ_frame;
    uint32_t occ, occ_next, used, lines;   // occ_next, occ_frame: kept in the slot of occurrence 0
    FbSample last, before;
} FbSlot;

typedef struct {
    FbSlot s[FB_SLOTS];
    uint64_t frame, prev_frame;   // the newest frame fed and the one fed before it
    uint32_t draws, prev_draws;   // draws fed for each
    uint64_t dropped;             // draws not watched: no slot free
} FbState;

enum { FB_NONE, FB_ZERO, FB_ABSENT };

static inline int fb_zero(const FbSample *s) { return !s->args[0] || !s->args[1]; }

static inline FbSlot *fb_slot(FbState *st, uint64_t ibuf, uint64_t vs, uint64_t fs, uint32_t occ, uint64_t frame) {
    uint64_t h = (ibuf * 0x9E3779B97F4A7C15ull ^ vs) * 0xC2B2AE3D27D4EB4Full ^ fs;
    h = (h ^ occ) * 0x9E3779B97F4A7C15ull;
    FbSlot *freed = NULL;
    for (uint32_t i = 0; i < FB_PROBE; i++) {
        FbSlot *s = &st->s[((uint32_t)(h >> 32) + i) & (FB_SLOTS - 1)];
        if (!s->used) { if (!freed) freed = s; break; }
        if (s->ibuf == ibuf && s->vs == vs && s->fs == fs && s->occ == occ) return s;
        if (!freed && s->last.frame + 8 < frame) freed = s;   // not drawn for a while: its slot is free again
    }
    if (!freed) return NULL;
    memset(freed, 0, sizeof *freed);
    freed->ibuf = ibuf, freed->vs = vs, freed->fs = fs, freed->occ = occ, freed->used = 1;
    return freed;
}

// Feeds one draw. FB_ZERO: the frame before cur drew nothing (0 indices or 0 instances) while the one before that and cur
// drew something; FB_ABSENT: that frame had no such draw at all while its neighbours had. *a and *b: the two older samples
// (ZERO: two frames back and the empty one; ABSENT: three and two frames back).
static inline int fb_feed(FbState *st, uint64_t ibuf, uint64_t vs, uint64_t fs, const FbSample *cur, FbSample *a, FbSample *b) {
    uint64_t f = cur->frame;
    if (f != st->frame) st->prev_frame = st->frame, st->prev_draws = st->draws, st->frame = f, st->draws = 0;
    st->draws++;
    uint64_t id = ibuf ? ibuf : cur->ind;
    FbSlot *base = fb_slot(st, id, vs, fs, 0, f);
    if (!base) { st->dropped++; return FB_NONE; }
    if (base->occ_frame != f) base->occ_frame = f, base->occ_next = 0;
    uint32_t occ = base->occ_next++;
    if (!base->last.frame) base->last.frame = f;   // claimed: not to be taken for a stale slot before it is filled
    FbSlot *s = occ ? fb_slot(st, id, vs, fs, occ, f) : base;
    if (!s) { st->dropped++; return FB_NONE; }
    int ev = FB_NONE;
    const FbSample *l = &s->last, *p = &s->before;
    if (p->frame && !fb_zero(cur) && !fb_zero(p)) {
        if (l->frame + 1 == f && p->frame + 2 == f && fb_zero(l)) ev = FB_ZERO;
        else if (l->frame + 2 == f && p->frame + 3 == f && !fb_zero(l) && st->prev_frame + 1 == f) ev = FB_ABSENT;
    }
    if (ev && s->lines >= FB_LINES) ev = FB_NONE;
    if (ev) s->lines++, *a = *p, *b = *l;
    // (a claimed, never filled sample has no words and is not history)
    if (l->ns) s->before = *l;
    s->last = *cur;
    return ev;
}
#endif
