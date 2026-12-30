// Adapted from MacNativeGames games/totk/runtime/game_patches.c @ ebe621d (MIT, Copyright (c) 2026 MacNativeGames
// contributors): runtime_frame_step_update (2338bb0: no 1/120 s floor) and the speed survey's player chain
// (world_survey.c player_actor).
// Frame rate: the frame limit and the real-time frame step, the host half of the patch sets fps60, realtime and cloth
// (the base project's TotK patch tables, not in this port).
//
// TotK's adaptive present-interval controller (main+0x8f26c8) turns the main thread's measured work into a number of
// 60 Hz ticks clamped to [minimum, maximum]; shipping data sets the minimum to 2 (30 fps), the set fps60 lowers it to
// 1. The controller still raises the interval when a frame does not fit. Shipping code then steps the game by whole
// vsyncs (VFR step main+0x7ede6c: ratio = interval * 0.5, seconds = interval / 60; global ratio at main+0x8f2394), so
// game speed is right only when frames take exactly their interval. With the set realtime both read the patch page
// instead: +0 ratio = seconds * 30, +4 seconds (1.4.3: +8 interval = seconds * 60, the producer's nominal interval
// before its half-step coefficient), the moving average of the last 5 display intervals, at most 1/15 s
// (slower frames slow the game down, as on the console) and at least 1/240 s, so a higher frame-rate cap only changes
// the pacer (frame_step_cap_ns, TOTK_FPS_LIMIT). The set cloth gives hair and cloth the same clock and needs realtime.
//
// The floor: with a shorter step (ratio below 0.125) 1.4.3 aborts within seconds of some save loads (issue #241, a
// 280 Hz monitor): Havok's hkDefaultMemoryImpl reports "Out of memory" for the buffer the physics pre-solve (profiler
// scope "TtPreSolve") resizes in main+0x1261630. Forced steps on the Depths save: 1/240 s plays, 1/244 s and shorter
// abort; the field, sky island and fight saves play at 1/280 s, the town save aborts after about 800 frames. The
// same short steps also crash a physics worker reading that buffer's contacts: an access violation in main+0x1292560
// or its caller main+0x1286870 (narrowphase contact setup, reached from the grid task main+0x12f1ea0), reading a
// Havok body's shape at body+0x78 as null or garbage (issues #29 and #92, 240 Hz monitors with fps_limit = display).
// Steps drawn from 1/252..1/230 s crash the Depths load there in seconds; 1/240..1/230 s plays. The frame limit
// stops at 240 too (LIMIT_MAX_HZ), so the floor only catches the average dipping under 1/240 s at that limit: a
// present late by less than a period keeps the pacer's phase (nvn_api_obj.c, pace), so the next display interval is
// shorter than the period. No limit makes the game run slower than the clock.
//
// The sample is the display time the pacer gives each present (nvnQueuePresentTexture), so the step follows the
// frames as shown, pacing waits included. With the step on, the pacer ignores the game's interval and holds a frame
// only to the frame limit (nvn_api_obj.c present_period): the controller's 2 or 3 vsyncs would only add latency. The
// vsync event stays at 60 Hz whatever the limit: the game does not wait for it each frame (1.4.3 shows its title at 144
// fps with the event at 60 Hz).
// One 64-bit and one 32-bit store per present; the guest reads the floats on its own threads, and each stays finite
// and in range whichever store it sees.
//
// The world clock (frame_step_world_us) sums the steps from the first present that finds the player actor away from
// the origin, where the title screen keeps it: the end of the first save load. Recorded and scripted input
// (input.c) runs on it, so a replay presses at the same game time at any frame rate and after a first load of any
// length; a later load (fast travel) still shifts what follows by its length.
//
// TOTK_TRACE=perf adds a line per 120 presents: fps, the game seconds stepped against wall seconds, and with
// TOTK_SPEED_PROBE=1 the player's position and ground speed (an independent check: Link runs at the same speed at
// any frame rate when game time follows wall time).
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "fnhook.h"
#include "za_timing.h"
#include "gfx.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define STEP_SAMPLES 5
#define STEP_MAX_S (1.0 / 15.0)    // longest step; a longer frame slows the game down
#define STEP_RESET_S 0.25          // a gap this long (loading, a debugger) restarts the average
#define STEP_FIRST_S (1.0 / 60.0)
#define STEP_MIN_S (1.0 / 240.0)   // shortest step; a shorter one makes the game's physics run out of memory

static _Atomic uint64_t *step_word;   // patch page +0: ratio (low float), seconds (high float)
static double step_now = STEP_FIRST_S;   // the step the patch page holds: what the game steps each frame
static _Atomic uint32_t *step_interval;   // patch page +8: seconds * 60 (patch set realtime)
static uint64_t last_ns;
static double samples[STEP_SAMPLES];
static unsigned sample_count, sample_next;

static void step_store(float seconds) {
    step_now = seconds;
    float ratio = seconds * 30.0f, interval = seconds * 60.0f;
    uint32_t lo, hi, iv;
    memcpy(&lo, &ratio, 4);
    memcpy(&hi, &seconds, 4);
    memcpy(&iv, &interval, 4);
    atomic_store_explicit(step_word, (uint64_t)lo | (uint64_t)hi << 32, memory_order_release);
    atomic_store_explicit(step_interval, iv, memory_order_release);
}

static void frame_limit_live(void);
static int za_on;        // Z-A 2.0.2 (set before the guest runs)
static int za_highfps;   // TOTK_ZA_HIGHFPS=1 on Z-A 2.0.2 (experimental): the frame limit may go above 60
static double za_effective_hz(double requested);
static int za_limit_hz(void);   // limit_hz, or 60 while a ladder climb holds a limit of 31..56

// TOTK_ZA_DYNSTEP (default on): the Z-A world step follows the frame rate below 60.
static int za_dynstep(void) {
    static int on = -1;
    if (on < 0) {
        const char *e = cfg_get("TOTK_ZA_DYNSTEP");
        on = !(e && !strcmp(e, "0"));
    }
    return on;
}

void frame_step_init(void) {
    int fps60 = rt_patch_set("fps60"), realtime = rt_patch_set("realtime"), cloth = rt_patch_set("cloth");
    if (realtime < 0) {
        rt_log("frame rate: no real-time step patch set, whole-vsync steps; fps60 patch %s",
               fps60 < 0 ? "absent (30 fps)" : "present");
        return;
    }
    if (!rt_patch_enabled(realtime) && rt_patch_enabled(cloth)) {
        rt_patch_disable(cloth);
        rt_log("frame rate: cloth clock off, it needs the real-time step (TOTK_REALTIME=0)");
    }
    if (rt_patch_enabled(realtime)) {
        step_word = (_Atomic uint64_t *)rt_patch_page();
        step_interval = (_Atomic uint32_t *)((uint8_t *)rt_patch_page() + 8);
        step_store((float)STEP_FIRST_S);
    }
    frame_limit_live();   // TOTK_FPS_LIMIT decides the set fps60 from the start
    rt_log("frame rate: present interval %s, %s", rt_patch_enabled(fps60) ? "1..3 (above 30 fps)" : "2..3 (shipping 30 fps)",
           step_word ? "real-time step (5-frame average of display intervals, at most 1/15 s)" : "whole-vsync steps");
}

int frame_step_realtime(void) { return step_word != NULL; }

// The frame limit (menu, TOTK_FPS_LIMIT, live): 30, 60, 90, 120, 144, any whole rate from 30 to 240, or display (the
// refresh rate of the window's monitor, at most 240). A higher number gives 240, the rate of the shortest step the
// game survives (STEP_MIN_S). Unset, the older TOTK_FPS60=0 still means 30. A limit of 30 switches the set
// fps60 off (the shipping minimum interval 2), every other limit switches it on; the controller reads its minimum
// interval from the patched sites each frame. With the real-time step the pacer holds frames to the limit; above 60
// only the pacer changes, as the step's floor is the limit's ceiling. Without it the game steps whole 60 Hz vsyncs and the pacer
// follows the game's interval, so the limit stops at 60.
#define LIMIT_MIN_HZ 30
#define LIMIT_MAX_HZ 240   // 1 / STEP_MIN_S
static int fps60_set = -2;
static unsigned limit_seen;
static int limit_read;
static int limit_hz = -1;   // 0: display; -1 before the first read

static int limit_parse(void) {
    const char *e = cfg_get("TOTK_FPS_LIMIT"), *old = cfg_get("TOTK_FPS60");
    if (!e || !*e) return old && !strcmp(old, "0") ? 30 : 60;
    if (!strcmp(e, "display")) return 0;
    char *end;
    long n = strtol(e, &end, 10);
    if (!*end && n > LIMIT_MAX_HZ) {
        rt_log("frame rate: TOTK_FPS_LIMIT=%s is above %d, where the game's physics runs out of memory; %d", e,
               LIMIT_MAX_HZ, LIMIT_MAX_HZ);
        return LIMIT_MAX_HZ;
    }
    if (!*end && n >= LIMIT_MIN_HZ) return (int)n;
    rt_log("frame rate: TOTK_FPS_LIMIT=%s is not %d..%d or display; 60", e, LIMIT_MIN_HZ, LIMIT_MAX_HZ);
    return 60;
}

static void frame_limit_live(void) {
    unsigned v = cfg_version();
    if (limit_read && v == limit_seen) return;
    limit_read = 1;
    limit_seen = v;
    int hz = limit_parse();
    if (hz == limit_hz) return;
    limit_hz = hz;
    if (fps60_set == -2) fps60_set = rt_patch_set("fps60");
    if (fps60_set >= 0) rt_patch_switch(fps60_set, hz != 30);
    if ((hz > 60 || hz == 0) && !step_word && !za_highfps)
        rt_log("frame rate: limits above 60 need %s; 60 fps", za_on ? "za_highfps = 1 (read at start)" : "the real-time step (TOTK_REALTIME=1)");
    else if (hz) rt_log("frame rate: limit %d fps", hz);
    else if (gfx_window_refresh_hz() > 0) rt_log("frame rate: limit at the monitor's refresh rate (%.3f Hz now)", gfx_window_refresh_hz());
    else rt_log("frame rate: limit at the monitor's refresh rate (60 until the window measures it)");
}

// A limit of 60 or 60/k fps on a monitor whose rate divided by a whole number is within 0.5% of it (59.94 Hz, 119.88
// Hz) paces at that exact rate: at exactly 60 against 59.94 the pacer makes one frame more than the monitor shows every
// 16.7 s, which mailbox drops and FIFO holds as a frame of latency until its queue is full. The rate is the one
// Windows reports for the monitor (gfx_window_win.c monitor_rate_hz, QueryDisplayConfig's rational rate). The
// real-time step follows the display times the pacer gives (frame_step_present), so game speed stays right at 59.94
// frames a second. 144 Hz, variable refresh and 60.000 Hz monitors keep the limit. 30 on a 59.94 Hz monitor paces at
// 29.97, just under LIMIT_MIN_HZ: the floor below allows the 0.5%.
// Ported from valentderah/totk-pc-recomp 42adf577 (behaviour from dkb-pc-recomp 1f213ae), adapted to this file.
static double monitor_locked_hz(int limit) {
    double r = gfx_window_refresh_hz();
    if (limit <= 0 || 60 % limit || r <= 0) return limit;
    double k = round(r / limit), m = k >= 1 ? r / k : 0;
    if (!(k >= 1 && fabs(m - limit) < limit * 0.005)) return limit;
    static _Atomic uint32_t said_mhz;
    uint32_t mhz = (uint32_t)(m * 1000 + 0.5);
    if (atomic_exchange_explicit(&said_mhz, mhz, memory_order_relaxed) != mhz && m != limit)
        rt_log("frame rate: limit %d fps paced at %.3f Hz, the %.3f Hz monitor's rate / %.0f", limit, m, r, k);
    return m;
}

uint64_t frame_step_cap_ns(void) {
    frame_limit_live();
    double hz = limit_hz ? monitor_locked_hz(limit_hz) : gfx_window_refresh_hz();
    if (hz < LIMIT_MIN_HZ * 0.995) hz = 60;   // display rate unknown (no window yet)
    if (hz > LIMIT_MAX_HZ) hz = LIMIT_MAX_HZ;
    return (uint64_t)(1e9 / hz + 0.5);
}

// The pacer's period for a present. TotK's real-time step: the cap. Z-A with TOTK_ZA_HIGHFPS=1 and a limit above 60 (and
// no scripted scene holding it at 60, za_effective_hz): the cap too. Otherwise the game's interval in 60 Hz ticks.
static double za_present_hz(void) {   // the rate Z-A paces at with TOTK_ZA_HIGHFPS: the limit, 60 inside a scripted scene; 60 when off
    if (!za_highfps) return 60;
    frame_limit_live();
    if (limit_hz == 30) return 60;
    double hz = limit_hz ? monitor_locked_hz(limit_hz) : gfx_window_refresh_hz();
    if (hz < LIMIT_MIN_HZ * 0.995) hz = 60;
    if (hz > LIMIT_MAX_HZ) hz = LIMIT_MAX_HZ;
    return za_effective_hz(hz);
}

uint64_t frame_step_present_period_ns(int interval) {
    if (frame_step_realtime()) return frame_step_cap_ns();
    if (za_highfps) {
        double hz = za_present_hz();
        if (hz > 60.5) return (uint64_t)(1e9 / hz + 0.5);
    }
    uint64_t period = (interval > 0 ? (uint64_t)interval : 1ull) * 1000000000ull / 60ull;
    if (za_on && za_dynstep()) {   // 40 and 45: without the step following, the game would run slow
        frame_limit_live();
        period = za_limit_period(period, za_limit_hz());
    }
    return period;
}

// The frame rate the limit gives, for the performance overlay: the setting, the monitor's rate for "display", 60 at
// most without the real-time step; 0 before the first frame read the setting.
double frame_step_limit_hz(void) {
    if (limit_hz < 0) return 0;
    int hz = za_on ? za_limit_hz() : limit_hz;
    double r = hz ? hz : gfx_window_refresh_hz();
    if (r < LIMIT_MIN_HZ) r = 60;
    if (!step_word && !za_highfps && r > 60) return 60;
    r = r > LIMIT_MAX_HZ ? LIMIT_MAX_HZ : r;
    return za_highfps ? za_effective_hz(r) : r;
}

// ---- TOTK_TRACE=perf speed lines
static uint64_t win_t0, win_frames, win_hist[4];   // win_hist: frames by present interval 1, 2, 3+ ([0] unused)
static double win_game;
static int probe = -1;
static float last_pos[3];
static uint64_t last_pos_ns;

static int read_guest(uint64_t a, void *out, size_t n) { return a && plat_mem_read(a, out, n); }
static uint64_t read_ptr(uint64_t a) {
    uint64_t p = 0;
    return read_guest(a, &p, 8) ? p : 0;
}
// The base project's 1.2.1: [main+0x4728538] +0x1e8 scene, its component 13 lists the resident actors; the one named
// "Player" has its position at +0x2b4 (MacNativeGames world_survey.c). Z-A has no such slot: the walk finds nothing.
static int player_pos(float xyz[3]) {
    uint64_t module = read_ptr(MOD_MAIN_BASE + 0x4728538),
             scene = module ? read_ptr(module + 0x1e8) : 0;
    int32_t count = 0;
    if (!scene || !read_guest(scene + 0x50, &count, 4) || count < 14 || count > 256) return 0;
    uint64_t comps = read_ptr(scene + 0x58), resident = comps ? read_ptr(comps + 13 * 8) : 0;
    if (!resident || !read_guest(resident + 0x20, &count, 4) || count < 1 || count > 64) return 0;
    uint64_t links = read_ptr(resident + 0x28);
    for (int i = 0; links && i < count; i++) {
        uint64_t data = read_ptr(links + (uint64_t)i * 0x70 + 8), actor = data ? read_ptr(data + 0x40) : 0;
        uint64_t name = actor ? read_ptr(actor + 0x218) : 0;
        char text[7];
        if (name && read_guest(name, text, 7) && !memcmp(text, "Player", 7))
            return read_guest(actor + 0x2b4, xyz, 12) && isfinite(xyz[0]) && isfinite(xyz[2]);
    }
    return 0;
}

static void speed_report(uint64_t now, double step, int interval) {
    if (!win_t0) {
        win_t0 = now;
        return;
    }
    win_frames++;
    win_game += step;
    win_hist[interval < 1 ? 1 : interval > 3 ? 3 : interval]++;
    if (win_frames < 120) return;
    if (probe < 0) {
        const char *e = cfg_get("TOTK_SPEED_PROBE");
        probe = e && !strcmp(e, "1");
    }
    double wall = (double)(now - win_t0) * 1e-9;
    char pos[160] = "";
    float p[3];
    if (probe && player_pos(p)) {
        double d = last_pos_ns ? hypot(p[0] - last_pos[0], p[2] - last_pos[2]) : 0,
               s = last_pos_ns ? (double)(now - last_pos_ns) * 1e-9 : 0;
        snprintf(pos, sizeof pos, "; player %.1f %.1f %.1f, %.2f m in %.3f s = %.2f m/s", p[0], p[1], p[2], d, s,
                 s > 0 ? d / s : 0);
        memcpy(last_pos, p, sizeof p);
        last_pos_ns = now;
    }
    if (step_word)
        rt_log("fps: %llu frames in %.3f s (%.1f fps), %.3f s game stepped, speed %.3f; interval 1/2/3+ %llu/%llu/%llu%s",
               (unsigned long long)win_frames, wall, (double)win_frames / wall, win_game, win_game / wall,
               (unsigned long long)win_hist[1], (unsigned long long)win_hist[2], (unsigned long long)win_hist[3], pos);
    else
        rt_log("fps: %llu frames in %.3f s (%.1f fps), whole-vsync steps; interval 1/2/3+ %llu/%llu/%llu%s",
               (unsigned long long)win_frames, wall, (double)win_frames / wall, (unsigned long long)win_hist[1],
               (unsigned long long)win_hist[2], (unsigned long long)win_hist[3], pos);
    win_t0 = now;
    win_frames = 0;
    win_game = 0;
    memset(win_hist, 0, sizeof win_hist);
}

static _Atomic int64_t world_us = -1;
static _Atomic uint64_t game_us;   // game time stepped since the first present (frame_step_ticks)
static uint64_t presents;
static uint64_t world_t0_ns;   // wall clock when the world clock started (speed check log)
static int world_speed_log;   // TOTK_WORLD_CLOCK_NOPLAYER=1: the speed check line below is logged

int64_t frame_step_world_us(void) { return atomic_load_explicit(&world_us, memory_order_relaxed); }
uint64_t frame_step_ticks(void) { return atomic_load_explicit(&game_us, memory_order_relaxed) * 60 / 1000000; }

static void world_clock(double dt, double step) {
    presents++;
    int64_t w = atomic_load_explicit(&world_us, memory_order_relaxed);
    if (w < 0) {
        // TOTK_WORLD_CLOCK_NOPLAYER=1 (default off): start the clock at the first present without finding the player.
        // player_pos reads the 1.2.1 scene offset, which 2.0.2 does not have, so the clock never starts on 2.0.2 without it.
        static int noplayer = -1;
        if (noplayer < 0) {
            const char *e = cfg_get("TOTK_WORLD_CLOCK_NOPLAYER");
            noplayer = e && !strcmp(e, "1");
        }
        world_speed_log = noplayer;
        float p[3] = {0.0f, 0.0f, 0.0f};
        if (!noplayer && (!player_pos(p) || fabsf(p[0]) + fabsf(p[2]) < 1.0f)) return;   // a few guest reads, until the load ends
        rt_log("frame step: world clock starts at present %llu, %.2f s after the guest started (the player at %.1f %.1f %.1f%s)",
               (unsigned long long)presents, rt_guest_start_ns ? (kern_now_ns() - rt_guest_start_ns) / 1e9 : 0.0, p[0],
               p[1], p[2], noplayer ? ", player not checked" : "");
        atomic_store_explicit(&world_us, 0, memory_order_relaxed);
        world_t0_ns = kern_now_ns();
        return;
    }
    if (!step_word) step = dt > STEP_MAX_S ? STEP_MAX_S : dt;   // whole-vsync steps: the display time stands in
    w += (int64_t)(step * 1e6 + 0.5);
    atomic_store_explicit(&world_us, w, memory_order_relaxed);
    if (world_speed_log && presents % 600 == 0) {   // speed check: world (game) seconds against wall seconds since the clock started
        double wall = (double)(kern_now_ns() - world_t0_ns) / 1e9, game = (double)w / 1e6;
        rt_log("frame step: world clock %.2f s, wall %.2f s, ratio %.3f", game, wall, wall > 0 ? game / wall : 0.0);
    }
}


// ---- Pokemon Legends: Z-A 2.0.2: native 60 fps with a world step that follows the real frame time
// Idea and sites from MonZaMac (github.com/lucabravi/MonZaMac, runtime/hle/framepace.c, MIT, Copyright (c) 2026
// Peiikai), after the "Dynamic 60 FPS" mod by Fl4sh9174; the code is our own. The game has a 60 fps frame mode (mode
// 0: present every vsync; 1 is the shipping 30 fps). The patch set fps60 (games/za/patches-v202-fps60.txt) forces mode
// 0 at main+0x1b296d8. In that mode the game steps its world by a period in nanoseconds read from two globals, 16666667
// (the 60 mode) and 33333334 (the 30 mode): at a fixed 60 the world would slow down with every frame over 16.7 ms.
// Each present the host writes the smoothed real display interval (5% new, 95% old; one gap over 0.25 s counts as
// 0.25) into the 60 mode's global when the rate falls under 58 fps, at most the 30 mode's period; at 58 fps and above
// the nominal period stays. A flag byte (main+0x610b980: loading, pause) keeps the nominal period while set (above
// 60, TOTK_ZA_FLAG_REALSTEP=1 lifts that). The
// globals sit in .rodata, which the loader seals read-only; their page is opened for writing once the values are
// confirmed. A game that does not hold 16666667 and 33333334 there (TotK, another Z-A build) is left alone.
// TOTK_FPS60=0 (patch set off) leaves the game at 30 fps with its own period.
#define ZA_STEP60 (MOD_MAIN_BASE + 0x3393e20ull)
#define ZA_STEP30 (MOD_MAIN_BASE + 0x3393e28ull)
#define ZA_STEP_FLAG (MOD_MAIN_BASE + 0x610b980ull)
#define ZA_NS60 16666667ull
#define ZA_NS30 33333334ull

static uint8_t za_flag_now;
static _Atomic uint64_t za_last_period = ZA_NS60;   // the step written last (the timeline hook's nominal)
static _Atomic uint64_t za_step_sum_ns;   // sum of the steps the host wrote (flag clear), for the world clock and the trace
static ZaRealStep za_rs = {0, 0, -1};
static double za_rs_hz;

// TOTK_ZA_CATCHUP_MS (default 250: a longer debt shows as the world running fast for a moment): the debt of a long frame made up over the next ones; more is a load.
static void za_real_step_init(void) {
    if (za_rs.max_behind < 0) {
        const char *e = cfg_get("TOTK_ZA_CATCHUP_MS");
        long long ms = e && *e ? atoll(e) : 250;
        za_rs.max_behind = (ms < 0 ? 250 : ms > 10000 ? 10000 : ms) * 1000000ll;
    }
}

static int za_flag_real;   // TOTK_ZA_FLAG_REALSTEP=1 (default off), with TOTK_ZA_HIGHFPS: the step follows the real time under the flag too

// How fast the game ran while the flag was up, above 60: a line when it drops, and every 10 s while it stays up.
static void za_flag_report(int flag, int64_t dns, uint64_t period) {
    static uint64_t real, game, frames;
    static int lines;
    if (flag && dns > 0 && dns <= 100000000ll) {
        real += (uint64_t)dns;
        game += period;
        frames++;
        if (real < 10000000000ull) return;
    } else if (flag)
        return;
    if (real >= 1000000000ull && lines < 60) {
        lines++;
        rt_log("frame rate: Z-A flag up %.1f s, %llu frames (%.1f fps): %.1f s of game time written, speed %.2f (za_flag_realstep=%d)",
               (double)real * 1e-9, (unsigned long long)frames, (double)frames * 1e9 / (double)real, (double)game * 1e-9,
               (double)game / (double)real, za_flag_real);
    }
    real = game = frames = 0;
}

static uint64_t za_world_step(uint64_t display_ns) {
    static int ok = -1, set = -2, band = -1, lastflag = -1, washeld;
    static uint64_t last_ns;
    static ZaFollow follow;
    if (ok == 0) return 0;
    if (ok < 0) {
        uint64_t v60 = 0, v30 = 0;
        if (!plat_mem_read(ZA_STEP60, &v60, 8) || !plat_mem_read(ZA_STEP30, &v30, 8)) return 0;
        if (v60 != ZA_NS60 || v30 != ZA_NS30) {
            ok = 0;
            return 0;
        }
        if (!plat_mem_protect(ZA_STEP60 & ~0xfffull, 0x1000, PLAT_PROT_RW)) {
            rt_log("frame rate: Z-A world step: cannot open the page of the step globals for writing: off");
            ok = 0;
            return 0;
        }
        set = rt_patch_set("fps60");
        ok = 1;
        rt_log("frame rate: Z-A world step follows the real frame time (60 mode period %llu ns, 30 mode %llu ns)",
               (unsigned long long)v60, (unsigned long long)v30);
    }
    _Atomic uint64_t *step = (_Atomic uint64_t *)(uintptr_t)ZA_STEP60;
    if (set < 0 || !rt_patch_enabled(set)) {   // the 30 fps setting: the game's own periods
        if (last_ns) atomic_store_explicit(step, ZA_NS60, memory_order_release);
        last_ns = 0;
        follow.smooth = 0;
        return 0;
    }
    static int dyn = -1;   // za_dynstep()
    if (dyn < 0) {
        dyn = za_dynstep();
        rt_log("frame rate: Z-A world step: TOTK_ZA_DYNSTEP=%d", dyn);
    }
    static int nlog;
    uint8_t flag = 0;
    plat_mem_read(ZA_STEP_FLAG, &flag, 1);
    za_flag_now = flag;
    int64_t dns = last_ns ? (int64_t)(display_ns - last_ns) : 0;
    last_ns = display_ns;
    // Nominal: 1/60, or the 40 / 45 limit's period, also while the flag is up (the frames keep that pace).
    int hz_limit = za_limit_hz();
    if ((hz_limit != limit_hz) != washeld) {
        washeld = hz_limit != limit_hz;
        za_follow_seed(&follow, hz_limit > 30 && hz_limit < 57 ? hz_limit : 60);
    }
    uint64_t period = dyn ? za_limit_period(ZA_NS60, hz_limit) : ZA_NS60;
    int fps = 60;
    double hz = za_present_hz();
    if (hz > 60.5) {   // TOTK_ZA_HIGHFPS above 60: the step follows the real time, the debt is made up (up to a second)
        if (hz != za_rs_hz) {
            static int nrs;
            if (nrs++ < 30) rt_log("frame rate: Z-A real-time step at %.1f fps", hz);
            za_rs_hz = hz;
            za_rs.ahead = za_rs.behind = za_rs.smooth = 0;
        }
        uint64_t nominal = (uint64_t)(1e9 / hz + 0.5);
        za_real_step_init();
        period = za_high_step(&za_rs, flag, za_flag_real, dns, nominal);
        if (dns > 100000000ll) last_ns = 0;
        za_flag_report(flag, dns, period);
        atomic_store_explicit(step, period, memory_order_release);
        atomic_store_explicit(&za_last_period, period, memory_order_relaxed);
        if (!flag) atomic_fetch_add_explicit(&za_step_sum_ns, period, memory_order_relaxed);
        return period;
    }
    if (za_rs_hz > 60.5) {
        za_rs_hz = 0;
        za_rs.ahead = za_rs.behind = za_rs.smooth = 0;
        // not measured above 60: the old average could stretch the first steps, and an empty one would be filled by the
        // first frame alone (a hitch there doubled the step for a moment)
        za_follow_seed(&follow, hz_limit > 30 && hz_limit < 57 ? hz_limit : 60);
        if (nlog++ < 30) rt_log("frame rate: Z-A real-time step off, back at 60");
    }
    if (dyn && !flag) {
        period = za_follow_step(&follow, dns, period, &fps);
    } else {
        follow.smooth = 0;
        follow.slow = 0;
    }
    if (dyn && dns > 100000000ll) last_ns = 0;   // a loading spike: start the measure again
    atomic_store_explicit(step, period, memory_order_release);
    atomic_store_explicit(&za_last_period, period, memory_order_relaxed);
    if (!flag) atomic_fetch_add_explicit(&za_step_sum_ns, period, memory_order_relaxed);
    int b = period == ZA_NS60 ? 0 : period == ZA_NS30 ? 2 : 1;
    if ((b != band || flag != lastflag) && nlog++ < 30)
        rt_log("frame rate: Z-A world step %.1f ms (%d fps, band %d, flag %u)", (double)period * 1e-6, fps, b, flag);
    band = b;
    lastflag = flag;
    return period;
}


// ---- Z-A time channels: telemetry and the world clock (TOTK_ZA_TRACE_JSONL, TOTK_ZA_WORLD_START_FRAMES)
// The game fills its timers from a table of step periods (main+0x3393e20: [0] the 60 fps mode, [1] the 30 mode):
// the call at 0x7001B29778 (hook in recomp/gen.py) has w20 = the table index and w22 = the channel (the function
// 0x70029f4214 takes the timers object in x0, the channel in w1, the index in w2). The counts per channel and index
// say which channel is the world's: its calls * period per real second is 1e9 when the game keeps up with the clock.
#define ZA_STEP_TABLE ZA_STEP60
#define ZA_CH_MAX 64
#define ZA_IDX_MAX 8
static int za_trace_on;   // TOTK_ZA_TRACE_JSONL is set
static _Atomic uint64_t za_ch_calls[ZA_CH_MAX][ZA_IDX_MAX];
static _Atomic uint64_t za_ch_bad;
static FILE *za_jsonl;
static int za_world_frames = 30;

// ---- Z-A NPC animation gates (TOTK_ZA_NPC_ANIM=full | game, default game)
// Adapted from LZA-Recomp runtime/hle/za_fixes.c (github.com/MrWifi1143/LZA-Recomp, MIT, Copyright (c) 2026
// raulzito12345rrs, Peiikai, MrWifi1143). The animation component evaluates its pose only once its counter has reached
// a threshold, with all the time since: ordinary NPCs get a new pose once in 60 frames. The hooks make the threshold
// always met (gate A: w1 skip, w2 threshold, x3 accumulated, x4 counter) and give gate B's result directly.
#define ZA_ANIM_GATE_A 0x7001e75b20ull
#define ZA_ANIM_GATE_A2 0x7001e75b78ull
#define ZA_ANIM_GATE_B 0x70029019f8ull
static _Atomic int za_npc_full;

static int za_gate_a(Cpu *c, uint64_t a) {
    (void)a;
    if (atomic_load_explicit(&za_npc_full, memory_order_relaxed) && !(c->x[1] & 1)) c->x[2] = 0x80000000u;
    return 0;
}
static int za_gate_b(Cpu *c, uint64_t a) {
    (void)a;
    if (!atomic_load_explicit(&za_npc_full, memory_order_relaxed)) return 0;
    if (!plat_mem_readable(c->x[4], 8) || !plat_mem_readable(c->x[1], 4)) return 0;
    uint64_t accp = 0;
    memcpy(&accp, (const void *)(uintptr_t)c->x[4], 8);
    if (!plat_mem_readable(accp, 4)) return 0;
    float acc, dt;
    memcpy(&acc, (const void *)(uintptr_t)accp, 4);
    memcpy(&dt, (const void *)(uintptr_t)c->x[1], 4);
    float zero = 0.0f;
    memcpy((void *)(uintptr_t)accp, &zero, 4);
    c->x[0] = za_gate_b_result(acc, dt);
    return 1;
}


// ---- Scripted scenes at 60 (TOTK_ZA_SCENE60=1 default, TOTK_ZA_SCENE60_SECONDS=4)
// Adapted from LZA-Recomp za_fixes.c scene60_hook: at 120/144 a scene the game scripts (Hotel Z room 202, the event
// waits for a FObj_Move_To walk) can lock up; from the first object lookup or scripted walk to 4 s after the last the
// pacer and the step run at 60.
#define ZA_SCRIPT_OBJ 0x7001517e30ull
#define ZA_MOVE_TO 0x7000ae3cb0ull
static _Atomic uint64_t za_scene60_until;
static uint64_t za_scene60_ns = 4000000000ull;
static int za_scene60_prev;
static int za_scene60_hook(Cpu *c, uint64_t a) {
    (void)c; (void)a;
    if (za_highfps) atomic_store_explicit(&za_scene60_until, kern_now_ns() + za_scene60_ns, memory_order_release);
    return 0;
}
int za_highfps_active(void) { return za_highfps; }   // (the menu: the switch is read at start)

// ---- Ladders at 40, 45 and above 60 (TOTK_ZA_LADDER60=1, default off; above 60 needs TOTK_ZA_HIGHFPS)
// Adapted from LZA-Recomp za_fixes.c ladder60 and warp.c player_body (cfb3b04, 91ba1c7): away from the game's own rates
// (30, 60) its step off the top of a ladder never moves the player, who falls back down. What in that step depends on the
// frame time is not known, so a climb runs at 60 until ZA_LADDER_HOLD_NS after its last step.
// The character bodies (vtable 0x7003be6218, position at +0x90, collision filter at +0x40) are found by the two functions
// that step every one of them; the player's is the oldest still stepped on the Player layer (none: the oldest of any).
#define ZA_BODY_STEP_A 0x7000081ce0ull
#define ZA_BODY_STEP_B 0x700004c3e8ull
#define ZA_BODY_VTABLE 0x7003be6218ull
#define ZA_LADDER_HOLD_NS 3000000000ull
#define ZA_NBODY 128
static struct { uint64_t o, first, last; } za_bodies[ZA_NBODY];   // first / last: za_body_present
static PlatMutex za_body_lock = PLAT_MUTEX_INIT;
static uint64_t za_body_present = 1;   // under za_body_lock
static int za_ladder_on;
static _Atomic uint64_t za_ladder_until;

static int za_body_hook(Cpu *c, uint64_t a) {
    (void)a;
    uint64_t o = c->x[0], vt = 0;
    if (!o || !plat_mem_read(o, &vt, 8) || vt != ZA_BODY_VTABLE) return 0;
    plat_mutex_lock(&za_body_lock);
    int i = 0, free_slot = -1;
    for (; i < ZA_NBODY && za_bodies[i].o != o; i++)
        if (free_slot < 0 && (!za_bodies[i].o || za_body_present - za_bodies[i].last > 300)) free_slot = i;
    if (i == ZA_NBODY && free_slot >= 0) i = free_slot, za_bodies[i].o = o, za_bodies[i].first = za_body_present;
    if (i < ZA_NBODY) za_bodies[i].last = za_body_present;
    plat_mutex_unlock(&za_body_lock);
    return 0;
}

static int za_player_body_pos(float p[3]) {
    uint64_t best = 0, best_first = ~0ull, any = 0, any_first = ~0ull;
    plat_mutex_lock(&za_body_lock);
    uint64_t now = za_body_present++;
    for (int i = 0; i < ZA_NBODY; i++) {
        uint64_t o = za_bodies[i].o, vt = 0;
        uint32_t filter = 0;
        if (!o || now - za_bodies[i].last > 30 || !plat_mem_read(o, &vt, 8) || vt != ZA_BODY_VTABLE) continue;
        if (za_bodies[i].first < any_first) any = o, any_first = za_bodies[i].first;
        if (plat_mem_read(o + 0x40, &filter, 4) && (filter & 0x1f) == 3 && za_bodies[i].first < best_first)
            best = o, best_first = za_bodies[i].first;
    }
    plat_mutex_unlock(&za_body_lock);
    int how = best ? 2 : 1;   // 2: on the Player layer, 1: none there, the oldest of any
    if (!best) best = any;
    return best && plat_mem_read(best + 0x90, p, 12) ? how : 0;
}

static int za_limit_hz(void) {
    return za_ladder_limit(limit_hz, kern_now_ns() < atomic_load_explicit(&za_ladder_until, memory_order_acquire));
}

// The rate the game runs at without a ladder hold.
static double za_rate_unheld(void) {
    frame_limit_live();
    double hz = limit_hz ? monitor_locked_hz(limit_hz) : gfx_window_refresh_hz();
    if (hz < LIMIT_MIN_HZ * 0.995) hz = 60;
    if (hz > LIMIT_MAX_HZ) hz = LIMIT_MAX_HZ;
    return !za_highfps && hz > 60 ? 60 : hz;
}

static void za_ladder_present(void) {
    if (!za_ladder_on) return;
    static ZaClimb climb;
    static int found, climbing_now, changed, lines;
    static uint64_t t0, frames, steps0;
    float p[3];
    int have = za_player_body_pos(p);
    if (have > found) {   // once for each way of picking it
        found = have;
        rt_log("[za] ladder: player body found at %.1f %.1f %.1f (%s)", p[0], p[1], p[2],
               have == 2 ? "Player layer" : "none on the Player layer: the oldest body");
    }
    uint64_t now = kern_now_ns(), until = atomic_load_explicit(&za_ladder_until, memory_order_relaxed);
    int climbing = za_climb_step(&climb, have ? p : NULL);
    if (climbing_now) frames++;
    if (climbing_now && now >= until && !climbing) {   // the hold is over: what it really ran at
        climbing_now = 0;
        double sec = (double)(now - t0) * 1e-9;
        if (changed && lines++ < 60)
            rt_log("[za] ladder: hold over after %.1f s (%.1f fps, mean world step %.2f ms), back to %.0f fps", sec,
                   (double)frames / sec,
                   (double)(atomic_load_explicit(&za_step_sum_ns, memory_order_relaxed) - steps0) * 1e-6 / (double)frames,
                   za_rate_unheld());
    }
    if (!climbing) return;
    atomic_store_explicit(&za_ladder_until, now + ZA_LADDER_HOLD_NS, memory_order_release);
    if (climbing_now) return;
    climbing_now = 1;
    t0 = now;
    frames = 0;
    steps0 = atomic_load_explicit(&za_step_sum_ns, memory_order_relaxed);
    double rate = za_rate_unheld();
    changed = za_ladder_limit(limit_hz, 1) != limit_hz || rate > 60.5;
    if (lines++ < 60)
        rt_log("[za] ladder: climb at %.0f fps at %.1f %.1f %.1f: %s", rate, p[0], p[1], p[2],
               changed ? "60 fps for now"
               : za_ladder_own_rate(rate) ? "the game's own rate, nothing changed"
                                          : "not the game's own rate, but the limit is not one a hold can raise");
}

static double za_effective_hz(double requested) {
    if (requested > 60 && kern_now_ns() < atomic_load_explicit(&za_ladder_until, memory_order_acquire)) return 60;
    uint64_t u = atomic_load_explicit(&za_scene60_until, memory_order_acquire);
    int held = u && kern_now_ns() < u && requested > 60;
    if (held != za_scene60_prev) {
        static int n;
        za_scene60_prev = held;
        if (n++ < 30) rt_log("[za] scripted scene: %s", held ? "60 fps for now" : "back to the frame limit");
    }
    return held ? 60 : requested;
}

// ---- Cutscene timelines at the real time (TOTK_ZA_CUTSCENE_SPEED=0 off), with TOTK_ZA_HIGHFPS only
// Adapted from LZA-Recomp za_fixes.c timeline_step. The timeline player's update advances its time by one game frame
// (at the 60 mode: 1/60 s) per update whatever the step: above 60 the opening ran too fast. The new time (s0, at the call
// 0x700102d380 from the player's update, return 0x70010275ec, x19 = the player) is scaled by the real time since the
// player's last update over the nominal 1/60 s. Players that already step by time (s1 * 60 * s2: battles) are left.
#define ZA_TIMELINE_SET_TIME 0x700102d380ull
#define ZA_TIMELINE_SET_RET 0x70010275ecull
static int za_timeline_hook(Cpu *c, uint64_t a) {
    (void)a;
    if (c->x[30] != ZA_TIMELINE_SET_RET || za_present_hz() <= 60.5) return 0;
    float t, old, s1, s2;
    uint32_t w = (uint32_t)c->v[0], w1 = (uint32_t)c->v[1], w2 = (uint32_t)c->v[2];
    memcpy(&t, &w, 4);
    memcpy(&s1, &w1, 4);
    memcpy(&s2, &w2, 4);
    if (!plat_mem_readable(c->x[19] + 0x90, 4)) return 0;
    memcpy(&old, (const void *)(uintptr_t)(c->x[19] + 0x90), 4);
    static struct { uint64_t player, at; } last[32];
    uint64_t now = kern_now_ns(), dt = atomic_load_explicit(&za_last_period, memory_order_relaxed);
    int k = 0;
    while (k < 31 && last[k].player && last[k].player != c->x[19]) k++;
    if (last[k].player == c->x[19]) {
        if (now - last[k].at < 100000000ull) dt = now - last[k].at;   // after a pause: the step as is, no jump
    }
    last[k].player = c->x[19];
    last[k].at = now;
    float nt;
    if (!za_timeline_scale(old, t, s1, s2, dt, ZA_NS60, &nt)) return 0;
    static int seen;
    if (seen < 6) { seen++; rt_log("[za] timeline %g -> %g (was %g, step %.2f ms)", old, nt, t, (double)dt * 1e-6); }
    memcpy(&w, &nt, 4);
    c->v[0] = (c->v[0] & ~(__uint128_t)0xffffffffu) | w;
    return 0;
}

void za_fps_init(void) {
    za_on = !RT_TOTK && rt_game_version == 202;
    if (!za_on) return;
    {
        const char *h = cfg_get("TOTK_ZA_HIGHFPS");
        za_highfps = h && !strcmp(h, "1");
        const char *sc = cfg_get("TOTK_ZA_SCENE60"), *ss = cfg_get("TOTK_ZA_SCENE60_SECONDS"), *cs = cfg_get("TOTK_ZA_CUTSCENE_SPEED");
        if (ss && atoi(ss) > 0) za_scene60_ns = (uint64_t)atoi(ss) * 1000000000ull;
        if (za_highfps) {
            rt_log("[za] TOTK_ZA_HIGHFPS=1 (experimental): frame limits above 60");
            if (!(sc && !strcmp(sc, "0"))) {
                rt_register_fnhook_at(ZA_SCRIPT_OBJ, za_scene60_hook);
                rt_register_fnhook_at(ZA_MOVE_TO, za_scene60_hook);
            }
            if (!(cs && !strcmp(cs, "0"))) rt_register_fnhook_at(ZA_TIMELINE_SET_TIME, za_timeline_hook);
            const char *fr = cfg_get("TOTK_ZA_FLAG_REALSTEP");
            za_flag_real = fr && !strcmp(fr, "1");
            if (za_flag_real) rt_log("[za] TOTK_ZA_FLAG_REALSTEP=1: the step follows the real time while the loading/pause flag is up");
        }
        const char *ld = cfg_get("TOTK_ZA_LADDER60");
        if (ld && !strcmp(ld, "1")) {
            za_ladder_on = 1;
            rt_register_fnhook_at(ZA_BODY_STEP_A, za_body_hook);
            rt_register_fnhook_at(ZA_BODY_STEP_B, za_body_hook);
            rt_log("[za] TOTK_ZA_LADDER60=1: ladder climbs run at 60 fps (limits 40, 45 and above 60; 30 and 60 are left alone)");
        }
    }
    {
        const char *m = cfg_get("TOTK_ZA_NPC_ANIM");
        atomic_store_explicit(&za_npc_full, m && !strcmp(m, "full"), memory_order_relaxed);
        if (m && !strcmp(m, "full")) {
            rt_register_fnhook_at(ZA_ANIM_GATE_A, za_gate_a);
            rt_register_fnhook_at(ZA_ANIM_GATE_A2, za_gate_a);
            rt_register_fnhook_at(ZA_ANIM_GATE_B, za_gate_b);
        }
        if (m && !strcmp(m, "full")) rt_log("[za] NPC animation every frame (TOTK_ZA_NPC_ANIM=full)");
    }
    const char *e = cfg_get("TOTK_ZA_TRACE_JSONL");
    za_trace_on = e && *e;
    const char *n = cfg_get("TOTK_ZA_WORLD_START_FRAMES");
    if (n && atoi(n) > 0) za_world_frames = atoi(n);
    if (za_trace_on) {
        char path[1024];
        if (e[0] == '/' || e[0] == '\\' || (e[0] && e[1] == ':')) snprintf(path, sizeof path, "%s", e);
        else {
            char exe[900];
            size_t k = 0;
            if (plat_exe_path(exe, sizeof exe)) {
                k = strlen(exe);
                while (k && exe[k - 1] != '/' && exe[k - 1] != '\\') k--;
            }
            snprintf(path, sizeof path, "%.*s%s", (int)k, exe, e);
        }
        za_jsonl = fopen(path, "w");
        if (!za_jsonl) rt_log("[za] TOTK_ZA_TRACE_JSONL: cannot open %s", path);
        else rt_log("[za] time channel trace to %s", path);
    }
}

void rt_za_trace_step(Cpu *c) {
    if (!za_trace_on) return;
    uint32_t idx = (uint32_t)c->x[20], ch = (uint32_t)c->x[22];
    if (ch >= ZA_CH_MAX || idx >= ZA_IDX_MAX) {
        atomic_fetch_add_explicit(&za_ch_bad, 1, memory_order_relaxed);
        return;
    }
    atomic_fetch_add_explicit(&za_ch_calls[ch][idx], 1, memory_order_relaxed);
}

static uint64_t za_tr_t0, za_tr_presents, za_tr_seq, za_tr_step_prev;
static int64_t za_tr_world_prev;

static void za_trace_present(uint64_t now_ns) {
    za_tr_presents++;
    if (!za_jsonl) return;
    if (!za_tr_t0) {
        za_tr_t0 = now_ns;
        za_tr_presents = 0;
        return;
    }
    if (now_ns - za_tr_t0 < 1000000000ull) return;
    double win = (double)(now_ns - za_tr_t0) * 1e-9;
    uint64_t tab[2] = {0, 0};
    plat_mem_read(ZA_STEP_TABLE, tab, 16);
    uint64_t sum = atomic_load_explicit(&za_step_sum_ns, memory_order_relaxed);
    int64_t w = atomic_load_explicit(&world_us, memory_order_relaxed);
    fprintf(za_jsonl,
            "{\"type\":\"sec\",\"sequence\":%llu,\"t0_ns\":%llu,\"t1_ns\":%llu,\"presents\":%llu,\"flag\":%u,"
            "\"table\":[%llu,%llu],\"world_us\":%lld,\"world_us_delta\":%lld,\"step_written_ns_sum\":%llu,\"bad\":%llu,\"channels\":[",
            (unsigned long long)za_tr_seq++, (unsigned long long)za_tr_t0, (unsigned long long)now_ns,
            (unsigned long long)za_tr_presents, za_flag_now, (unsigned long long)tab[0], (unsigned long long)tab[1],
            (long long)w, (long long)(w >= 0 && za_tr_world_prev >= 0 ? w - za_tr_world_prev : 0),
            (unsigned long long)(sum - za_tr_step_prev), (unsigned long long)atomic_load_explicit(&za_ch_bad, memory_order_relaxed));
    int first = 1;
    for (int ch = 0; ch < ZA_CH_MAX; ch++)
        for (int i = 0; i < ZA_IDX_MAX; i++) {
            uint64_t n = atomic_exchange_explicit(&za_ch_calls[ch][i], 0, memory_order_relaxed);
            if (!n) continue;
            double per = za_tr_presents ? (double)n / (double)za_tr_presents : 0;
            double nsps = i < 2 ? (double)n * (double)tab[i] / win : 0;
            fprintf(za_jsonl, "%s{\"ch\":%d,\"idx\":%d,\"calls\":%llu,\"calls_per_present\":%.3f,\"ns_per_s\":%.0f}", first ? "" : ",", ch, i,
                    (unsigned long long)n, per, nsps);
            first = 0;
        }
    fprintf(za_jsonl, "]}\n");
    fflush(za_jsonl);
    za_tr_step_prev = sum;
    za_tr_world_prev = w;
    za_tr_t0 = now_ns;
    za_tr_presents = 0;
}

static void za_event(const char *ev) {
    rt_log("[za] world clock: %s", ev);
    if (za_jsonl) {
        fprintf(za_jsonl, "{\"type\":\"world\",\"event\":\"%s\",\"t_ns\":%llu}\n", ev, (unsigned long long)kern_now_ns());
        fflush(za_jsonl);
    }
}

// The world clock for Z-A: the sum of the steps written while the flag is clear (game time, as in TotK). A load shows
// as the flag raised or as a gap of 250 ms or more between presents (the flag was never seen up in the first runs: the
// game does not present while it loads). The clock starts za_world_frames presents in a row after the last load sign;
// a run with no load sign at all starts it TOTK_ZA_WORLD_FALLBACK_S (default 60) seconds after the guest started.
// The measured speed (ns_per_s of the time channels, world_us against wall) tells whether this was right.
static void za_world_clock(uint64_t period, uint64_t display_ns) {
    static int raised, clear_run, paused;
    static uint64_t prev_ns;
    uint8_t flag = za_flag_now;
    int gap = prev_ns && display_ns - prev_ns >= 250000000ull;
    prev_ns = display_ns;
    int64_t w = atomic_load_explicit(&world_us, memory_order_relaxed);
    if (flag || gap) {
        raised = 1;
        clear_run = 0;
        if (w >= 0 && !paused && flag) { paused = 1; za_event("pause"); }
        if (w >= 0 && gap && !flag) za_event("gap");
        if (flag) return;
    }
    if (w < 0) {
        static double fallback_s = -1;
        if (fallback_s < 0) {
            const char *e = cfg_get("TOTK_ZA_WORLD_FALLBACK_S");
            fallback_s = e && atof(e) > 0 ? atof(e) : 60.0;
        }
        int late = !raised && rt_guest_start_ns && (kern_now_ns() - rt_guest_start_ns) / 1e9 >= fallback_s;
        if (!late && (!raised || ++clear_run < za_world_frames)) return;
        atomic_store_explicit(&world_us, 0, memory_order_relaxed);
        world_t0_ns = kern_now_ns();
        za_event(late ? "start (no load seen, fallback)" : "start");
        return;
    }
    if (paused) { paused = 0; za_event("resume"); }
    atomic_store_explicit(&world_us, w + (int64_t)(period / 1000), memory_order_relaxed);
}

void za_npc_present(void);   // za_npc.c

void frame_step_present(uint64_t display_ns, int interval) {
    frame_limit_live();
    za_npc_present();
    za_ladder_present();
    uint64_t za_period = za_world_step(display_ns);
    za_trace_present(display_ns);
    {
        static int seen_iv = -1, niv;   // the present interval the game asks for, logged when it changes
        if (interval != seen_iv && niv++ < 10) rt_log("frame rate: present interval %d", interval);
        seen_iv = interval;
    }
    double step = 0, dt = last_ns ? (double)(display_ns - last_ns) * 1e-9 : 0;
    if (step_word && last_ns) {
        if (dt > STEP_RESET_S || dt < 0.001) {
            sample_count = sample_next = 0;
        } else {
            if (dt > STEP_MAX_S) dt = STEP_MAX_S;
            samples[sample_next++ % STEP_SAMPLES] = dt;
            if (sample_count < STEP_SAMPLES) sample_count++;
            double sum = 0;
            for (unsigned i = 0; i < sample_count; i++) sum += samples[i];
            step = sum / sample_count;
            if (step < STEP_MIN_S) step = STEP_MIN_S;
            step_store((float)step);
        }
    }
    last_ns = display_ns;
    // The game clock of untimed script lines: what the game stepped this frame, the patch page's step with the
    // real-time step (kept through a reset), whole vsyncs without it.
    double game = step_word ? step_now : za_script_step(za_period, interval, za_highfps, limit_hz);
    atomic_store_explicit(&game_us, atomic_load_explicit(&game_us, memory_order_relaxed) + (uint64_t)(game * 1e6 + 0.5),
                          memory_order_relaxed);
    int noplayer_za = 0;
    if (za_period && za_on) {
        const char *e = cfg_get("TOTK_WORLD_CLOCK_NOPLAYER");
        noplayer_za = e && !strcmp(e, "1");
    }
    if (za_period && za_on && !noplayer_za) za_world_clock(za_period, display_ns);
    else world_clock(dt, step);
    if (rt_trace & RT_TRACE_PERF) speed_report(display_ns, step, interval);
}

