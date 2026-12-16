// The subgroup plan of runtime/vk_sg_plan.h (which stages are pinned, how many lanes the translator is told) for
// GPUs this machine does not have, and a lane model of the translator's warp emulation. Built and run by
// tests/sg_plan_check.py; prints each failure and exits 1 on any.
//
// The device rows are shapes, not measured drivers: an NVIDIA-like GPU (32 only), RDNA-like (32-64, pin on every
// stage or compute only), GCN-like (64 only) and Intel-like (8-32).
#include <stdio.h>
#include <string.h>

#include "vk_sg_plan.h"

static int fails;
#define CHECK(cond, ...) do { if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

enum { VS = SG_STAGE_VERTEX, FS = SG_STAGE_FRAGMENT, CS = SG_STAGE_COMPUTE, ALL = VS | FS | CS };

typedef struct {
    const char *name;
    int size_control, pin_on;
    uint32_t want, min, max, required, device;
    uint32_t pin, told[3], below32;
} Row;

static const Row ROWS[] = {
    {"nvidia-like", 1, 1, 32, 32, 32, ALL, 32, ALL, {32, 32, 32}, 0},
    {"nvidia-like, pin off", 1, 0, 32, 32, 32, ALL, 32, 0, {32, 32, 32}, 0},
    {"rdna-like, all stages", 1, 1, 32, 32, 64, ALL, 64, ALL, {32, 32, 32}, 0},
    {"rdna-like, compute only", 1, 1, 32, 32, 64, CS, 64, CS, {64, 64, 32}, 0},
    {"rdna-like, pin off", 1, 0, 32, 32, 64, ALL, 64, 0, {64, 64, 64}, 0},
    {"rdna-like, no size control", 0, 1, 32, 32, 64, ALL, 64, 0, {64, 64, 64}, 0},
    {"gcn-like", 1, 1, 32, 64, 64, ALL, 64, 0, {64, 64, 64}, 0},
    {"rdna-like, VK_SUBGROUP=64", 1, 1, 64, 32, 64, ALL, 64, ALL, {64, 64, 64}, 0},
    {"intel-like, pin 32 on compute", 1, 1, 32, 8, 32, CS, 16, CS, {16, 16, 32}, VS | FS},
    {"intel-like, no pin", 0, 1, 32, 8, 32, 0, 16, 0, {16, 16, 16}, ALL},
    {"lavapipe-like", 1, 1, 32, 8, 8, CS, 8, 0, {8, 8, 8}, ALL},
};

static void plan_rows(void) {
    for (size_t i = 0; i < sizeof ROWS / sizeof ROWS[0]; i++) {
        const Row *r = &ROWS[i];
        SgPlan p = sg_plan(r->size_control, r->pin_on, r->want, r->min, r->max, r->required, r->device);
        CHECK(p.pin_stages == r->pin, "%s: pin stages %#x, want %#x", r->name, p.pin_stages, r->pin);
        CHECK(!memcmp(p.told, r->told, sizeof p.told), "%s: told %u/%u/%u, want %u/%u/%u", r->name, p.told[0],
              p.told[1], p.told[2], r->told[0], r->told[1], r->told[2]);
        CHECK(p.below32 == r->below32, "%s: below32 %#x, want %#x", r->name, p.below32, r->below32);
        // A pinned stage is told the pinned size; an unpinned one the device's size.
        for (int s = 0; s < 3; s++)
            CHECK(p.told[s] == (p.pin_stages & sg_plan_stage[s] ? r->want : r->device), "%s: stage %d", r->name, s);
    }
}

static void ops_and_fit(void) {
    CHECK(sg_ops_missing_stages(ALL, 0xff) == 0, "all ops, all stages");
    CHECK(sg_ops_missing_stages(FS | CS, 0xff) == VS, "no vertex subgroup ops");
    CHECK(sg_ops_missing_stages(ALL, SG_OP_BASIC | SG_OP_BALLOT | SG_OP_SHUFFLE) == ALL, "no vote");
    uint32_t l1024[3] = {1024, 1, 1}, l256[3] = {16, 16, 1}, l64[3] = {64, 1, 1};
    CHECK(sg_pin_fits(l1024, 32, 32), "1024 in 32 x 32");
    CHECK(!sg_pin_fits(l1024, 16, 32), "1024 not in 16 x 32");
    CHECK(sg_pin_fits(l256, 16, 32), "256 in 16 x 32");
    CHECK(sg_pin_fits(l64, 0, 32), "unknown limit allows");
}

// Lane model of the translator (Ryujinx.Graphics.Shader InstEmitWarp/InstEmitMove/HelperFunctionManager): for a
// subgroup of `phys` lanes, told `told` lanes, each Maxwell warp of 32 lanes must see the 32-bit ballot of its own
// lanes, its own lane id, and SHFL.IDX within itself. Formulas as the translator emits them.
static uint32_t ballot_word(const int *pred, int phys, int word) {   // OpGroupNonUniformBallot, component `word`
    uint32_t m = 0;
    for (int l = word * 32; l < word * 32 + 32 && l < phys; l++)
        if (pred[l]) m |= 1u << (l & 31);
    return m;
}

static void lane_model(int phys, int told) {
    int pred[128], val[128];
    for (int l = 0; l < phys; l++) pred[l] = (l * 7 + 3) % 5 < 2, val[l] = 1000 + l;
    for (int l = 0; l < phys; l++) {
        int warp = l / 32;
        uint32_t want = 0;   // the 32-lane Maxwell ballot of this lane's warp
        for (int j = 0; j < 32; j++)
            if (pred[warp * 32 + j]) want |= 1u << j;
        uint32_t got;
        if (told <= 32) got = ballot_word(pred, phys, 0);
        else if (told == 64) got = (l & 32) ? ballot_word(pred, phys, 1) : ballot_word(pred, phys, 0);
        else got = ballot_word(pred, phys, l >> 5);
        CHECK(got == want, "ballot phys %d told %d lane %d: %08x want %08x", phys, told, l, got, want);
        int lane_id = told <= 32 ? l : (l & 0x1f);
        CHECK(lane_id == l % 32, "lane id phys %d told %d lane %d: %d", phys, told, l, lane_id);
        for (int src = 0; src < 32; src++) {   // SHFL.IDX, full warp (clamp 31, segment mask 0)
            int idx = told <= 32 ? src : ((l & 0x60) | src);
            CHECK(idx < phys && val[idx] == val[warp * 32 + src], "shuffle phys %d told %d lane %d src %d", phys, told, l, src);
        }
    }
}

int main(void) {
    plan_rows();
    ops_and_fit();
    lane_model(32, 32);
    lane_model(64, 64);
    lane_model(128, 128);
    lane_model(32, 64);   // told more than the GPU runs: the 64-lane code is still right with 32 lanes
    lane_model(32, 128);
    if (fails) {
        printf("%d failures\n", fails);
        return 1;
    }
    printf("sg_plan_check: ok\n");
    return 0;
}
