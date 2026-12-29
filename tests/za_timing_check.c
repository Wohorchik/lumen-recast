// Z-A frame timing arithmetic (runtime/za_timing.h): the real-time step, the timeline scaling and the NPC gate result.
// Built and run by tests/za_timing_check.py.
#include <stdio.h>
#include <stdlib.h>

#include "za_timing.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void steady(unsigned hz) {   // frames exactly on time: the steps add up to the real time
    ZaRealStep s = {0, 0, 250000000ll};
    uint64_t period = (uint64_t)(1e9 / hz + 0.5), real = 0, world = 0;
    for (int i = 0; i < hz * 20; i++) {
        uint64_t st = za_real_step_calc(&s, period, period);
        CHECK(st >= period / 2 && st <= ZA_T_NS30, "%u Hz step %llu out of range", hz, (unsigned long long)st);
        real += period;
        world += st;
    }
    CHECK(llabs((long long)world - (long long)real) < (long long)period, "%u Hz steady: world %llu real %llu", hz, (unsigned long long)world, (unsigned long long)real);
}

static void jitter(unsigned hz) {   // uneven frames (a third early, a third late): the world follows within one period
    ZaRealStep s = {0, 0, 250000000ll};
    uint64_t period = (uint64_t)(1e9 / hz + 0.5), real = 0, world = 0;
    uint64_t pat[3] = {period / 3, period / 3 * 2, period * 3};   // averages one period
    for (int i = 0; i < 3000; i++) {
        uint64_t r = pat[i % 3];
        world += za_real_step_calc(&s, r, period);
        real += r;
    }
    CHECK(llabs((long long)world - (long long)real) < (long long)(period * 2 + ZA_T_NS30), "%u Hz jitter: world %llu real %llu", hz, (unsigned long long)world, (unsigned long long)real);
}

static void stall(unsigned hz, uint64_t stall_ns, int expect_all_made_up) {
    ZaRealStep s = {0, 0, 250000000ll};
    uint64_t period = (uint64_t)(1e9 / hz + 0.5), real = 0, world = 0;
    for (int i = 0; i < hz * 2; i++) {   // warm
        world += za_real_step_calc(&s, period, period);
        real += period;
    }
    uint64_t w0 = world, r0 = real;
    uint64_t st = za_real_step_calc(&s, stall_ns, period);
    CHECK(st <= ZA_T_NS30, "stall step %llu above 33.3 ms", (unsigned long long)st);
    world += st;
    real += stall_ns;
    for (int i = 0; i < hz * 6; i++) {   // recover: no step above 33.3 ms, no speed-up beyond the debt
        uint64_t x = za_real_step_calc(&s, period, period);
        CHECK(x <= ZA_T_NS30, "recovery step %llu", (unsigned long long)x);
        world += x;
        real += period;
    }
    long long lag = (long long)(real - r0) - (long long)(world - w0);   // real time the world did not make up
    if (expect_all_made_up) CHECK(llabs(lag) < (long long)ZA_T_NS30, "%u Hz %llu ns stall: %lld ns not made up", hz, (unsigned long long)stall_ns, lag);
    else CHECK(lag > 2000000000ll, "%u Hz %llu ns stall: a load must not be made up, lag %lld", hz, (unsigned long long)stall_ns, lag);
}

int main(void) {
    steady(60); steady(120); steady(144);
    jitter(120); jitter(144);
    stall(120, 40000000ull, 1);    // 40 ms hitch: made up
    stall(144, 80000000ull, 1);    // 80 ms: made up
    stall(120, 3000000000ull, 0);  // 3 s: a load, only 250 ms of it is made up (by 33.3 ms steps over the next frames)
    // above 60 under the game's flag: off, the nominal period (frames of 16.7 ms at 120 run the game at half speed);
    // on, the real time with the same limits as with the flag down
    {
        uint64_t nom = 8333333ull, off = 0, on = 0, real = 0;
        ZaRealStep a = {0, 5000000ull, 250000000ll}, b = {0, 0, 250000000ll};
        for (int i = 0; i < 120; i++) {
            off += za_high_step(&a, 1, 0, 16666667, nom);
            on += za_high_step(&b, 1, 1, 16666667, nom);
            real += 16666667;
        }
        CHECK(off == 120 * nom && !a.behind, "flag, setting off: %llu", (unsigned long long)off);
        CHECK(on == real, "flag, setting on: %llu real %llu", (unsigned long long)on, (unsigned long long)real);
        ZaRealStep c = {0, 0, 250000000ll}, d = {0, 0, 250000000ll};
        static const int64_t seq[] = {8333333, 2000000, 40000000, 8333333, 90000000, 8333333, 3000000};
        for (int i = 0; i < 7; i++) za_high_step(&c, 0, 0, seq[i], nom), za_high_step(&d, 0, 1, seq[i], nom);
        {   // a battle runs with the flag clear: with the setting on its step is averaged too, at the game's speed
            ZaRealStep v = {0, 0, 250000000ll};
            uint64_t prev = 0, sum = 0, spread = 0, wall = 0;
            for (int i = 0; i < 1200; i++) {
                int64_t t = i & 1 ? 14700000 : 10400000;
                uint64_t s = za_high_step(&v, 0, 1, t, nom);
                if (i < 600) continue;
                sum += s, wall += (uint64_t)t;
                if (prev && (s > prev ? s - prev : prev - s) > spread) spread = s > prev ? s - prev : prev - s;
                prev = s;
            }
            CHECK(spread < 500000, "flag down, setting on: step moves by %llu ns", (unsigned long long)spread);
            CHECK(sum > wall * 99 / 100 && sum < wall * 101 / 100, "flag down, setting on: speed %.3f", (double)sum / (double)wall);
        }
        {   // 50 and 10 ms frames in turn: 30 ms each on average, so the game keeps its speed
            ZaRealStep u = {0, 0, 250000000ll};
            uint64_t game = 0, wall = 0;
            for (int i = 0; i < 400; i++) {
                int64_t t = i & 1 ? 10000000 : 50000000;
                uint64_t v = za_high_step(&u, 1, 1, t, nom);
                if (i >= 100) game += v, wall += (uint64_t)t;
            }
            CHECK(game > wall * 97 / 100 && game < wall * 103 / 100, "flag, uneven frames: game %llu real %llu",
                  (unsigned long long)game, (unsigned long long)wall);
        }
        uint64_t one = za_high_step(&b, 1, 1, 40000000, nom);
        CHECK(one > 16666667 && one <= 19000000, "flag, setting on: one long frame must not jump the step, %llu", (unsigned long long)one);
        // frames of 12 and 20 ms in turn (rolling softlocks on uneven steps): the step stays within 10% of the average
        ZaRealStep e = {0, 0, 250000000ll};
        uint64_t prev = 0, sum = 0, spread = 0;
        real = 0;
        for (int i = 0; i < 1200; i++) {
            int64_t t = i & 1 ? 20000000 : 12000000;
            uint64_t v = za_high_step(&e, i >= 60, 1, t, nom);
            if (i < 600) continue;
            sum += v, real += (uint64_t)t;
            if (prev && (v > prev ? v - prev : prev - v) > spread) spread = v > prev ? v - prev : prev - v;
            prev = v;
        }
        CHECK(spread < 1600000, "flag: step moves by %llu ns from frame to frame", (unsigned long long)spread);
        CHECK(sum > real * 97 / 100 && sum < real * 103 / 100, "flag: speed %.3f", (double)sum / (double)real);
        CHECK(za_high_step(&b, 1, 1, 200000000, nom) == nom && !b.behind, "a gap over 0.1 s is a load");
        CHECK(za_high_step(&b, 1, 1, 0, nom) == nom, "no measure");
    }
    // ladders: which rates a hold changes, and the world step around a hold at 40 and 45
    {
        CHECK(za_ladder_own_rate(30) && za_ladder_own_rate(59.94) && za_ladder_own_rate(60) && za_ladder_own_rate(57), "30 and 60 are own");
        CHECK(!za_ladder_own_rate(40) && !za_ladder_own_rate(45) && !za_ladder_own_rate(50) && !za_ladder_own_rate(120), "40, 45, 50, 120 are not");
        static const int same[] = {0, 30, 57, 60, 90, 120, 144};
        for (int i = 0; i < 7; i++) CHECK(za_ladder_limit(same[i], 1) == same[i], "limit %d: a hold leaves it", same[i]);
        CHECK(za_ladder_limit(31, 1) == 60 && za_ladder_limit(56, 1) == 60, "31 and 56 are held");
        for (int limit = 40; limit <= 45; limit += 5) {
            CHECK(za_ladder_limit(limit, 0) == limit, "no climb, limit %d", limit);
            uint64_t slow = za_limit_period(ZA_T_NS60, limit), held = za_limit_period(ZA_T_NS60, za_ladder_limit(limit, 1));
            CHECK(slow > ZA_T_NS60 && held == ZA_T_NS60, "%d: pacer %llu, held %llu", limit, (unsigned long long)slow, (unsigned long long)held);
            ZaFollow f = {0, 0};
            int fps;
            for (int i = 0; i < 100; i++) za_follow_step(&f, (int64_t)slow, slow, &fps);
            CHECK(fps == limit, "%d: measured %d", limit, fps);
            za_follow_seed(&f, 60);   // the hold starts; the first frame still has the old length
            CHECK(za_follow_step(&f, (int64_t)slow, held, &fps) == ZA_T_NS60, "%d: first held frame", limit);
            for (int i = 0; i < 180; i++) CHECK(za_follow_step(&f, ZA_T_NS60, held, &fps) == ZA_T_NS60, "%d: held step at frame %d", limit, i);
            za_follow_seed(&f, limit);   // the hold ends
            uint64_t st = za_follow_step(&f, ZA_T_NS60, slow, &fps);
            CHECK(llabs((long long)st - (long long)slow) < 700000, "%d: first step after the hold %llu", limit, (unsigned long long)st);
        }
        ZaFollow f = {0, 0};   // a load forgets the measure
        int fps;
        za_follow_seed(&f, 45);
        CHECK(za_follow_step(&f, 200000000, ZA_T_NS60, &fps) == ZA_T_NS60 && !f.slow && f.smooth == 0 && fps == 60, "a load");
    }
    // timeline: one update advances 1.0 (s1 = frame time, s2 = 0.5: by time 0.5*... not matching), at 120 Hz it must advance half
    float nt;
    CHECK(za_timeline_scale(10.0f, 11.0f, 0.0166667f, 0.5f, 8333333ull, ZA_T_NS60, &nt) && fabsf(nt - 10.5f) < 1e-4f, "timeline 120 Hz: %g", nt);
    CHECK(za_timeline_scale(10.0f, 11.0f, 0.0166667f, 0.5f, ZA_T_NS60, ZA_T_NS60, &nt) && fabsf(nt - 11.0f) < 1e-4f, "timeline 60 Hz: %g", nt);
    CHECK(za_timeline_scale(10.0f, 11.0f, 0.0069444f, 0.5f, 6944444ull, ZA_T_NS60, &nt) && fabsf(nt - 10.4166f) < 1e-3f, "timeline 144 Hz: %g", nt);
    // a player the game steps by time (s1 * 60 * s2 = the advance) is left alone (battles: "You are challenged ...")
    CHECK(!za_timeline_scale(5.0f, 5.0f + 0.0083333f * 60.0f * 1.0f, 0.0083333f, 1.0f, 8333333ull, ZA_T_NS60, &nt) && nt == 5.0f + 0.0083333f * 60.0f, "by-time player scaled");
    // a 1 s delay of the same update scales up, bounded by the caller's 100 ms cap (here 100 ms = 6 frames)
    CHECK(za_timeline_scale(0.0f, 1.0f, 0.0166667f, 0.5f, 100000000ull, ZA_T_NS60, &nt) && fabsf(nt - 6.0f) < 0.01f, "timeline late: %g", nt);
    // ladder: 6 presents straight up start the hold; walking, a teleport, standing and a lost body don't
    ZaClimb cl = {{0}, 0, 0};
    float p[3] = {1.0f, 2.0f, 3.0f};
    int on = 0;
    for (int i = 0; i < 6; i++) { p[1] += 0.01f; on = za_climb_step(&cl, p); }
    CHECK(!on, "ladder: held after 5 steps");
    p[1] += 0.01f;
    CHECK(za_climb_step(&cl, p), "ladder: 6 steps up");
    p[1] -= 0.01f;
    CHECK(za_climb_step(&cl, p), "ladder: down counts too");
    p[1] += 0.01f, p[0] += 0.01f;
    CHECK(!za_climb_step(&cl, p), "ladder: a step sideways ends it");
    for (int i = 0; i < 10; i++) { p[1] += 0.5f; CHECK(!za_climb_step(&cl, p), "ladder: a jump of 50 cm is no climb"); }
    for (int i = 0; i < 10; i++) CHECK(!za_climb_step(&cl, p), "ladder: standing");
    for (int i = 0; i < 5; i++) { p[1] += 0.01f; za_climb_step(&cl, p); }
    CHECK(!za_climb_step(&cl, NULL), "ladder: no body");
    p[1] += 0.01f;
    CHECK(!za_climb_step(&cl, p), "ladder: the run starts over after it");
    // the 40 and 45 limits
    CHECK(za_limit_period(16666666, 40) == 25000000, "limit 40");
    CHECK(za_limit_period(16666666, 45) == 22222222, "limit 45");
    CHECK(za_limit_period(33333333, 40) == 33333333, "limit 40, the game asks for 30");
    CHECK(za_limit_period(16666666, 60) == 16666666, "limit 60");
    CHECK(za_limit_period(16666666, 58) == 16666666, "limit 58: the step would not follow");
    CHECK(za_limit_period(33333333, 30) == 33333333, "limit 30");
    CHECK(za_limit_period(16666666, 0) == 16666666, "limit display");
    // At 40/45 fps without the high-FPS switch, untimed scripts must follow the world.
    CHECK(fabs(40 * za_script_step(25000000, 1, 0, 40) - 1.0) < 1e-7, "script clock 40");
    CHECK(fabs(45 * za_script_step(22222222, 1, 0, 45) - 1.0) < 1e-7, "script clock 45");
    CHECK(fabs(30 * za_script_step(0, 2, 0, 30) - 1.0) < 1e-7, "script clock native 30");
    CHECK(fabs(120 * za_script_step(8333333, 1, 1, 120) - 1.0) < 1e-6, "script clock 120");
    // NPC gate B
    uint64_t r = za_gate_b_result(0.25f, 0.5f);
    float f; uint32_t b = (uint32_t)r; memcpy(&f, &b, 4);
    CHECK((r >> 32) == 1 && fabsf(f - 0.75f) < 1e-6f, "gate b: %g", f);
    r = za_gate_b_result(0.9f, 0.5f); b = (uint32_t)r; memcpy(&f, &b, 4);
    CHECK(f == 1.0f, "gate b clamp: %g", f);
    if (fails) { printf("%d failures\n", fails); return 1; }
    printf("za_timing_check: ok\n");
    return 0;
}
