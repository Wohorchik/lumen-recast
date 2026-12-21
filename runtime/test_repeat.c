// TOTK_TEST_REPEAT=1 (default off), for comparing test runs of one build. Never for play.
//
// Input: a load takes a different number of presents in every run, and an input script runs on presents, so walking that
// starts during a load covers a different distance each time. Script lines at tick TOTK_TEST_ANCHOR (default 1500) and
// later are therefore held until the world is drawn after a loading screen, plus SETTLE_FRAMES; they then run with the
// same spacing, as if the load had ended at the anchor.
//
// Randomness: the entropy the guest asks for comes from a stream seeded with TOTK_TEST_SEED (default 1).
//
// Not covered: guest thread order, the system tick (real time) and how long streaming takes.
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "test_repeat.h"

#define LOAD_DRAWS 10      // a loading screen draws 2 (title screen ~125, the world above 1000)
#define WORLD_DRAWS 500
#define WORLD_RUN 5        // frames in a row
#define SETTLE_FRAMES 30   // also covers the lag between the guest's present and the flushed frame

static _Atomic uint64_t world_frame;   // first frame of the world after the first load; 0 before

int test_repeat_on(void) {
    static _Atomic int on = -1;
    int v = atomic_load_explicit(&on, memory_order_relaxed);
    if (v < 0) {
        const char *e = cfg_get("TOTK_TEST_REPEAT");
        v = e && !strcmp(e, "1");
        if (v && !(rt_trace & RT_TRACE_GFX)) {   // the draws of a frame are counted only under the gfx trace
            rt_log("test repeat: needs TOTK_TRACE=gfx; off");
            v = 0;
        }
        atomic_store_explicit(&on, v, memory_order_relaxed);
    }
    return v;
}

int rt_random(void *out, size_t n) {
    if (!test_repeat_on()) return plat_random(out, n);
    static _Atomic uint64_t counter;
    const char *e = cfg_get("TOTK_TEST_SEED");
    uint64_t seed = e && *e ? strtoull(e, NULL, 0) : 1;
    for (size_t at = 0; at < n; at += 8) {   // splitmix64
        uint64_t z = seed + atomic_fetch_add_explicit(&counter, 1, memory_order_relaxed) * 0x9e3779b97f4a7c15ull;
        z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
        z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
        z ^= z >> 31;
        memcpy((uint8_t *)out + at, &z, n - at < 8 ? n - at : 8);
    }
    return 1;
}

void test_repeat_frame(uint64_t frame, uint64_t draws) {
    static int loading, run;
    if (!test_repeat_on() || atomic_load_explicit(&world_frame, memory_order_relaxed)) return;
    if (draws < LOAD_DRAWS) loading = 1;
    if (!loading || draws <= WORLD_DRAWS) {
        run = 0;
        return;
    }
    if (++run < WORLD_RUN) return;
    atomic_store_explicit(&world_frame, frame - (WORLD_RUN - 1), memory_order_release);
    rt_log("test repeat: world drawn from frame %llu", (unsigned long long)(frame - (WORLD_RUN - 1)));
}

uint64_t test_repeat_script_tick(uint64_t frame, uint64_t tick) {
    static uint64_t anchor, base;
    if (!test_repeat_on()) return tick;
    if (!anchor) {
        const char *e = cfg_get("TOTK_TEST_ANCHOR");
        anchor = e && atoll(e) > 0 ? (uint64_t)atoll(e) : 1500;
    }
    uint64_t world = atomic_load_explicit(&world_frame, memory_order_acquire);
    if (!world || frame < world + SETTLE_FRAMES) return tick < anchor ? tick : anchor - 1;
    if (!base) {
        base = tick;
        rt_log("test repeat: script tick %llu runs at frame %llu (game tick %llu)", (unsigned long long)anchor,
               (unsigned long long)frame, (unsigned long long)tick);
    }
    return anchor + (tick - base);
}
