// runtime/flicker_blip.h: which made-up indirect draws count as empty or missing for one frame.
#include <stdio.h>
#include <stdlib.h>

#include "flicker_blip.h"

static FbState st;
static int fails;

static int feed(uint64_t frame, uint64_t ibuf, uint64_t fs, uint32_t count, uint32_t inst) {
    FbSample c = {.frame = frame, .ns = frame * 1000, .ind = ibuf + 0x100, .args = {count, inst}}, a, b;
    return fb_feed(&st, ibuf, 1, fs, &c, &a, &b);
}

#define EXPECT(x, want) do { int got = (x); if (got != (want)) { printf("line %d: got %d, want %d\n", __LINE__, got, want); fails++; } } while (0)

static void reset(void) { memset(&st, 0, sizeof st); }

int main(void) {
    // one empty frame between two drawn ones: 0 instances, then 0 indices
    for (int word = 0; word < 2; word++) {
        reset();
        EXPECT(feed(10, 7, 2, 36, 2), FB_NONE);
        EXPECT(feed(11, 7, 2, word ? 0 : 36, word ? 2 : 0), FB_NONE);
        EXPECT(feed(12, 7, 2, 36, 2), FB_ZERO);
        EXPECT(feed(13, 7, 2, 36, 2), FB_NONE);
    }
    // two empty frames are culling, not a blip
    reset();
    feed(10, 7, 2, 36, 1), feed(11, 7, 2, 36, 0), feed(12, 7, 2, 36, 0);
    EXPECT(feed(13, 7, 2, 36, 1), FB_NONE);
    EXPECT(feed(14, 7, 2, 36, 1), FB_NONE);
    // a draw seen for the first time empty says nothing
    reset();
    feed(10, 7, 2, 36, 0);
    EXPECT(feed(11, 7, 2, 36, 1), FB_NONE);
    // two draws of one mesh in a frame are kept apart: only the second one blinks
    reset();
    for (uint64_t f = 10; f <= 12; f++) {
        EXPECT(feed(f, 7, 2, 36, 1), FB_NONE);
        EXPECT(feed(f, 7, 2, 36, f == 11 ? 0 : 1), f == 12 ? FB_ZERO : FB_NONE);
    }
    // other shaders, other draw
    reset();
    feed(10, 7, 2, 36, 1), feed(11, 7, 3, 36, 0);
    EXPECT(feed(12, 7, 2, 36, 1), FB_NONE);
    // absent for one frame while other draws were there
    reset();
    feed(10, 7, 2, 36, 1), feed(10, 9, 2, 3, 1);
    feed(11, 7, 2, 36, 1), feed(11, 9, 2, 3, 1);
    feed(12, 9, 2, 3, 1);
    EXPECT(feed(13, 7, 2, 36, 1), FB_ABSENT);
    // a frame without any watched draw is not "absent"
    reset();
    feed(10, 7, 2, 36, 1), feed(11, 7, 2, 36, 1);
    EXPECT(feed(13, 7, 2, 36, 1), FB_NONE);
    // one draw reports FB_LINES times at most
    reset();
    int n = 0;
    for (uint64_t f = 10; f < 60; f++) n += feed(f, 7, 2, 36, f & 1) == FB_ZERO;
    EXPECT(n, FB_LINES);
    // many meshes over many frames: stale slots are taken again, nothing is dropped
    reset();
    for (uint64_t f = 1; f < 200; f++)
        for (uint64_t m = 0; m < 2000; m++) feed(f, 0x1000 + (f / 20) * 2000 + m, 2, 3, 1);
    EXPECT((int)st.dropped, 0);
    if (fails) return 1;
    puts("flicker_blip_check: ok");
    return 0;
}
