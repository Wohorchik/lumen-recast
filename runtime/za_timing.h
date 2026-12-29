// Pure arithmetic of the Z-A frame timing (frame_rate.c), kept free of the runtime so tests/za_timing_check.c can run it.
// real_step, timeline_step's scaling and the NPC gate's result are adapted from LZA-Recomp (github.com/MrWifi1143/LZA-Recomp,
// runtime/hle/fps60.c and za_fixes.c, MIT, Copyright (c) 2026 raulzito12345rrs, Peiikai, MrWifi1143).
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

#define ZA_T_NS60 16666667ull
#define ZA_T_NS30 33333334ull

// The pacer's period under a limit above 30 and under 57 fps (40, 45), where the world step follows the rate: the game's own interval, or the limit's if longer. The
// world step follows the frames as shown (za_world_step), so game speed stays right.
static inline uint64_t za_limit_period(uint64_t interval_ns, int limit_hz) {
    if (limit_hz <= 30 || limit_hz >= 57) return interval_ns;
    uint64_t cap = (1000000000ull + (uint64_t)limit_hz / 2) / (uint64_t)limit_hz;
    return cap > interval_ns ? cap : interval_ns;
}

// Untimed script clock follows the selected Z-A world period, even below 60 Hz.
static inline double za_script_step(uint64_t period_ns, int interval, int highfps, int limit_hz) {
    return period_ns && (highfps || limit_hz == 40 || limit_hz == 45) ? (double)period_ns * 1e-9 : (interval > 0 ? interval : 1) / 60.0;
}

// A step from the real time since the last present: at least half the period (two presents close together), the time a
// short step took for granted taken off the next ones, at most 33.3 ms; a longer frame's rest is made up over the next
// frames, up to max_behind ns (more is a load).
typedef struct { uint64_t ahead, behind; int64_t max_behind; uint64_t smooth; } ZaRealStep;

static inline uint64_t za_real_step_calc(ZaRealStep *s, uint64_t real, uint64_t nominal) {
    uint64_t lo = nominal / 2, hi = ZA_T_NS30, dt = real > s->ahead ? real - s->ahead : 0;
    s->ahead = dt < lo ? lo - dt : 0;
    if (dt < lo) dt = lo;
    dt += s->behind;
    s->behind = dt > hi ? dt - hi : 0;
    if (s->behind > (uint64_t)s->max_behind) s->behind = (uint64_t)s->max_behind;
    return dt > hi ? hi : dt;
}

// The step of one present above 60 (TOTK_ZA_HIGHFPS). No measure or a gap over 0.1 s (a load) gives the nominal period,
// and so does the game's flag (main+0x610b980: loading, pause) unless flag_real (TOTK_ZA_FLAG_REALSTEP): a frame longer
// than nominal would then slow the game down for as long as the flag is up. The nominal period drops the debt.
// With flag_real the step is not each frame's own time but its running average (1/10 per present), flag up or clear (a
// battle runs with it clear), at most 33.3 ms and under the flag at least the nominal period:
// LZA-Recomp and the community 60 fps patch hold one exact period
// under the flag because rolling softlocked on uneven steps, and PokeZ-ARecomp found the same stuck roll when the step
// jumped from frame to frame and cured it with an averaged duration (runtime/hle/framepace.c, MIT, Hexveil404).
static inline uint64_t za_high_step(ZaRealStep *s, int flag, int flag_real, int64_t dns, uint64_t nominal) {
    if (dns <= 0 || dns > 100000000ll) {
        s->ahead = s->behind = s->smooth = 0;
        return nominal;
    }
    // the average takes each frame's whole time (at most the 0.1 s above): cut to 33.3 ms first, uneven frames lost time
    s->smooth = s->smooth ? (s->smooth * 9 + (uint64_t)dns + 5) / 10 : (uint64_t)dns;
    uint64_t avg = s->smooth < ZA_T_NS30 ? s->smooth : ZA_T_NS30;
    if (flag || flag_real) {
        s->ahead = s->behind = 0;
        if (flag) return flag_real && avg > nominal ? avg : nominal;
        return avg > nominal / 2 ? avg : nominal / 2;
    }
    return za_real_step_calc(s, (uint64_t)dns, nominal);
}

// The timeline player's new time: old + (t - old) * dt / nominal. Players the game already steps by time (|t - old -
// s1 * 60 * s2| within 10%) are left: returns 0 and *out = t. Otherwise 1.
static inline int za_timeline_scale(float old, float t, float s1, float s2, uint64_t dt, uint64_t nominal, float *out) {
    float by_time = s1 * 60.0f * s2;
    *out = t;
    if (by_time > 0 && fabsf((t - old) - by_time) <= 0.1f * by_time) return 0;
    *out = old + (t - old) * (float)((double)dt / (double)nominal);
    return 1;
}

// A ladder climb as the player's body shows it: straight up or down (x and z unchanged to 0.1 mm, y by 3 mm to 15 cm a
// present) for 6 presents in a row. p NULL (no body): the run starts over. Returns 1 while climbing.
typedef struct { float last[3]; int have, run; } ZaClimb;

static inline int za_climb_step(ZaClimb *s, const float *p) {
    if (!p) { s->have = s->run = 0; return 0; }
    float dx = p[0] - s->last[0], dy = fabsf(p[1] - s->last[1]), dz = p[2] - s->last[2];
    int climb = s->have && fabsf(dx) < 1e-4f && fabsf(dz) < 1e-4f && dy > 0.003f && dy < 0.15f;
    memcpy(s->last, p, sizeof s->last);
    s->have = 1;
    s->run = climb ? (s->run < 6 ? s->run + 1 : 6) : 0;
    return s->run >= 6;
}

// The world step under 60 (za_world_step): the smoothed real display interval (5% new, 95% old) takes over below 57 fps
// and gives way again above 59.
typedef struct { double smooth; int slow; } ZaFollow;   // smooth: seconds per frame, 0: no measure

// The pacer's rate changed by itself (a ladder hold starts or ends): the measure starts from the new rate, not from
// the old average, which would take about a second to follow.
static inline void za_follow_seed(ZaFollow *s, int hz) {
    s->smooth = 1.0 / hz;
    s->slow = hz < 57;
}

// The step for a frame dns after the last one; period: the nominal one. *fps: the smoothed rate, 60 without a measure.
static inline uint64_t za_follow_step(ZaFollow *s, int64_t dns, uint64_t period, int *fps) {
    *fps = 60;
    if (dns <= 0 || dns > 100000000ll) {   // above 0.1 s: a load, not the frame rate
        s->smooth = 0;
        s->slow = 0;
        return period;
    }
    double dt = (double)dns * 1e-9;
    s->smooth = s->smooth > 0 ? dt * 0.05 + s->smooth * 0.95 : dt;
    *fps = (int)floor(1.0 / s->smooth + 0.01);   // an exact 40 must not read as 39
    if (!s->slow && *fps < 57) s->slow = 1;
    else if (s->slow && *fps > 59) s->slow = 0;
    if (s->slow) {
        period = *fps > 0 ? (uint64_t)(1e9 / *fps) : ZA_T_NS30;
        if (period > ZA_T_NS30) period = ZA_T_NS30;
    }
    return period;
}

// Ladders (TOTK_ZA_LADDER60): 30 and 60 are the game's own rates (57 to 59 pace and step as 60).
static inline int za_ladder_own_rate(double hz) { return hz <= 30.5 || (hz > 56.5 && hz <= 60.5); }

// The frame limit while a climb is held: 60 instead of 31 to 56 (40, 45). Above 60 za_effective_hz holds the rate.
static inline int za_ladder_limit(int limit_hz, int held) { return held && limit_hz > 30 && limit_hz < 57 ? 60 : limit_hz; }

// The NPC animation gate B: the accumulated time + dt, clamped to 1 s; the returned bits have bit 32 set.
static inline uint64_t za_gate_b_result(float acc, float dt) {
    float t = acc + dt;
    if (t > 1.0f) t = 1.0f;
    uint32_t b;
    memcpy(&b, &t, 4);
    return (uint64_t)b | 0x100000000ull;
}
