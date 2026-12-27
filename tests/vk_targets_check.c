// The target history of runtime/vk_targets.h: which draws may be skipped while their pipeline builds.
#include <stdio.h>
#include "vk_targets.h"

static int fails;
#define CHECK(x) do { if (!(x)) printf("FAIL line %d: %s\n", __LINE__, #x), fails++; } while (0)

static TargetHist frames(uint64_t first, uint64_t last, uint64_t step) {
    TargetHist h = {0};
    for (uint64_t f = first; f <= last; f += step) target_hist_note(&h, f);
    return h;
}

int main(void) {
    TargetHist h = frames(10, 10, 1);
    // default: exactly the previous frame, one frame is enough
    CHECK(target_hist_recent(&h, 11, 0));
    CHECK(!target_hist_recent(&h, 12, 0));
    CHECK(!target_hist_new(&h, 11, 0));
    CHECK(target_hist_new(&h, 10, 0));
    // two frames: one frame is not enough
    CHECK(!target_hist_recent(&h, 11, 1));
    CHECK(target_hist_new(&h, 11, 1));

    // every second frame (two alternating sets): per-frame after four renders
    h = frames(2, 8, 2);
    CHECK(!target_hist_recent(&h, 10, 0));
    CHECK(target_hist_recent(&h, 10, 1));
    CHECK(!target_hist_recent(&h, 11, 1));   // three frames ago
    h = frames(2, 6, 2);
    CHECK(!target_hist_recent(&h, 8, 1));    // three renders

    // made once over a few frames: the fourth frame still waits, also when asked after its first pass
    h = frames(100, 102, 1);
    CHECK(!target_hist_recent(&h, 103, 1));
    target_hist_note(&h, 103);
    CHECK(!target_hist_recent(&h, 103, 1));
    CHECK(target_hist_new(&h, 103, 1));
    CHECK(target_hist_recent(&h, 104, 1));
    CHECK(!target_hist_new(&h, 104, 1));
    target_hist_note(&h, 103);               // a second pass of the same frame counts once
    CHECK(target_hist_recent(&h, 104, 1));

    // established, then unused: recency starts over, but it is not a new target again
    h = frames(1, 20, 1);
    CHECK(!target_hist_recent(&h, 500, 1));
    CHECK(!target_hist_new(&h, 500, 1));
    target_hist_note(&h, 500);
    CHECK(!target_hist_recent(&h, 501, 1));
    CHECK(!target_hist_new(&h, 501, 1));
    CHECK(target_hist_recent(&h, 501, 0));

    // exactly four frames, asked within the fourth's successor and much later
    h = frames(1, 4, 1);
    target_hist_note(&h, 50);
    CHECK(!target_hist_new(&h, 50, 1));
    CHECK(!target_hist_new(&h, 51, 1));

    // never rendered
    h = (TargetHist){0};
    CHECK(!target_hist_recent(&h, 1, 1));
    CHECK(target_hist_new(&h, 1, 1));

    puts(fails ? "vk_targets: FAILED" : "vk_targets: ok");
    return fails != 0;
}
