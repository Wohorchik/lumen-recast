// Pokémon Legends: Z-A's dynamic resolution, held at the full size (TOTK_ZA_NODRS=1, default off).
//
// When a frame is slow the game draws its scene into the top-left rectangle of its full-size targets (the G-buffer's
// viewport shrinks 1920x1080 -> 1920x864 -> 1536x864 -> ... -> 1056x592, as vk_dlaa.c's "dlaa viewport" log shows) and scales
// it up later. The rest of those targets keeps older frames, and an upscaler that wants one render size (DLAA takes no
// smaller input than its output) needs the whole target drawn every frame.
//
// 2.0.2: the controller is the function at 0x7100112e74 (module addresses here are 0x70.. = the Ghidra address - 1 << 32). It
// keeps a ring of frame times, turns them into a load against the frame budget (16.7, 33.3, 50, 66.7 ms by the swap
// interval), steps the level down (max 6) when the load is over a limit and up again after 14 calm frames, and applies a new
// level by two calls of the settings writer at 0x7100141c48: the scale in X (table 0x7103307400) and in Y (table
// 0x71033079c0), as float settings. Only those two calls are skipped here, those that come from the controller: the
// settings keep the full size they start with. The rest of the controller (its frame-time ring, the frame pacing and the
// 30 fps mode that share its code) runs as the game wrote it.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "fnhook.h"
#include "host.h"
#include "platform/platform.h"

#define ZA_SETTING_WRITER 0x7000141c48ull
#define ZA_DRS_CONTROLLER_LO 0x7000112e74ull   // the controller, up to the next function (the getter at 0x7100113488)
#define ZA_DRS_CONTROLLER_HI 0x7000113488ull

static int g_writes_open;   // frames left in which the controller's writes pass even under NODRS (a change of the scene scale)
static int setting_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    if (res_scene_share() > 0 || g_writes_open > 0) return 0;   // a fixed scene scale: the controller's writes are what apply it
    uint64_t lr = c->x[30];   // where the writer was called from
    if (lr <= ZA_DRS_CONTROLLER_LO || lr > ZA_DRS_CONTROLLER_HI) return 0;
    static int n;
    if (n++ < 8) rt_log("[za] TOTK_ZA_NODRS: the dynamic resolution's change of scale skipped (call %d, from %#llx)", n, (unsigned long long)lr);
    return 1;
}


// TOTK_ZA_SCENE_SCALE=<percent 25..100> (default off): every level of the dynamic resolution's scale tables is set to this
// share, so the game draws its scene into the top-left part of its full-size targets, as it does under load, but always
// at that size. The tables: X at 0x7003307400, Y at 0x70033079c0 (float per level). TOTK_ZA_SCENE_LOG=1 logs them.
#define ZA_SCALE_X 0x7003307400ull
#define ZA_SCALE_Y 0x70033079c0ull
#define ZA_SCALE_LEVELS 8

// The share of the full-size targets the scene is drawn at: TOTK_ZA_SCENE_SCALE (percent), 0 when off. Read live.
double za_scene_share(void) {
    const char *v = cfg_get("TOTK_ZA_SCENE_SCALE");
    double pct = v && *v ? atof(v) : 0;
    return pct >= 25 && pct <= 100 ? pct / 100.0 : 0;
}

// Every frame (the controller runs once per frame): the share asked for (res_scene_share: a DLSS mode or
// TOTK_ZA_SCENE_SCALE) goes into every level of the scale tables, and the controller's level is put one off so it writes
// the scale again when the share changed. Off again: the game's own tables come back.
static float g_orig[2][ZA_SCALE_LEVELS];
static int g_have_orig, g_protect_failed;

static int controller_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t t[2] = {ZA_SCALE_X, ZA_SCALE_Y};
    if (!g_have_orig) {
        for (int i = 0; i < 2; i++) memcpy(g_orig[i], (void *)(uintptr_t)t[i], sizeof g_orig[i]);
        rt_log("[za] scale table X: %g %g %g %g %g %g %g %g", g_orig[0][0], g_orig[0][1], g_orig[0][2], g_orig[0][3], g_orig[0][4], g_orig[0][5], g_orig[0][6], g_orig[0][7]);
        rt_log("[za] scale table Y: %g %g %g %g %g %g %g %g", g_orig[1][0], g_orig[1][1], g_orig[1][2], g_orig[1][3], g_orig[1][4], g_orig[1][5], g_orig[1][6], g_orig[1][7]);
        for (int i = 0; i < 2; i++)
            if (!plat_mem_protect(t[i] & ~4095ull, 4096 * 2, PLAT_PROT_RW)) g_protect_failed = 1;
        g_have_orig = 1;
    }
    static double applied;   // the share the tables hold now (0: the game's own)
    double k = res_scene_share();
    if (g_writes_open > 0) g_writes_open--;
    if (k == applied || g_protect_failed) return 0;
    g_writes_open = 300;
    for (int i = 0; i < 2; i++) {
        float *f = (float *)(uintptr_t)t[i];
        for (int j = 0; j < ZA_SCALE_LEVELS; j++) f[j] = k > 0 ? (float)k : g_orig[i][j];
    }
    int *lvl = (int *)(uintptr_t)(c->x[0] + 0x40);   // the controller's level: one off, so it applies the table again
    rt_log("[za] scene scale %g -> %g (level %d -> %d)", applied, k, *lvl, *lvl ? 0 : 1);
    *lvl = *lvl ? 0 : 1;
    applied = k;
    return 0;
}

// The engine's system config read (0x7001b2fc30, x1 = the info struct): info + 0x28 points to the dynamic resolution's data,
// a byte (on) and four floats (as LZA-Recomp's za_fixes.c logs them).
#define ZA_CONFIG_READ 0x7001b2fc30ull
void za_res_config(uint64_t info);
static int config_hook(Cpu *c, uint64_t addr) {
    uint64_t info = c->x[1];
    rt_call_original(c, addr);
    uint64_t drs = *(uint64_t *)(uintptr_t)(info + 0x28);
    if (drs) {
        float *f = (float *)(uintptr_t)(drs + 4);
        rt_log("[za] dynamic resolution data: on %d, floats %g %g %g %g (raw %08x %08x)", *(uint8_t *)(uintptr_t)drs, f[0], f[1], f[2], f[3],
               *(uint32_t *)(uintptr_t)drs, *(uint32_t *)(uintptr_t)(drs + 4));
    }
    za_res_config(info);
    return 1;
}

// Called from res_init (resolution.c) before the guest runs. The hooks only watch until a scene scale (TOTK_ZA_SCENE_SCALE, a DLSS mode) or TOTK_ZA_RES is set.
void za_drs_init(void) {
    rt_register_fnhook_at(ZA_DRS_CONTROLLER_LO, controller_hook);
    rt_register_fnhook_at(ZA_CONFIG_READ, config_hook);
    if (!rt_knob("ZA_NODRS", "1")) return;
    rt_register_fnhook_at(ZA_SETTING_WRITER, setting_hook);
    rt_log("[za] TOTK_ZA_NODRS: the game's dynamic resolution is held at the full size (the controller's settings writes are skipped)");
}
