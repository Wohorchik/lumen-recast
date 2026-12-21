// Pokémon Legends: Z-A's draw distance, TOTK_DRAW_DISTANCE=1|2|4|10 (default 1 = the game's own). Z-A 2.0.2 only.
//
// Port of LZA-Recomp's "Draw Distance (Detail)" (runtime/hle/za_fixes.c, branch LegendsZA, MrWifi1143, MIT):
//   * model levels of detail: the scenes' trinity_ModelLodSetting entries ("Field": trees, props, buildings 50 / 100 /
//     150 m) reach 0x7001091700 (x3: the distances), which copies them into a registry entry (made by 0x7001096050, the
//     distances at +0x58) that the renderer reads every frame;
//   * small props' streaming: the factory 0x70010e3ed0 (x2 -> a FlatBuffer {0 realize, 1 unrealize, ..}) says how near
//     the player a block's props appear (70 m). Scaled at most x4, only for groups under 150 m (the far ones would bring
//     in the whole city);
//   * model culling: trinity_ModelCullingSetting (0x70010930d4, x3: two floats, 65 / 130 m in Lumiose), past which a
//     loaded model is not drawn. At most x4.
// The addresses are the Ghidra ones minus 1 << 32.
//
// Research: TOTK_ZA_LOD_K, TOTK_ZA_SENSOR_K, TOTK_ZA_MCULL_K set one factor each, over the setting's (1 = that part
// stays the game's; the hook still logs what the game asks for).
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "fnhook.h"
#include "host.h"

#define ZA_LOD_SETTING_ADD 0x7001091700ull
#define ZA_LOD_ENTRY_MAKE 0x7001096050ull
#define ZA_SENSOR_MAKE 0x70010e3ed0ull
#define ZA_MODEL_CULL_SET 0x70010930d4ull

static float g_lod_k, g_sensor_k, g_mcull_k;
static unsigned g_lod_n, g_sensor_n, g_mcull_n;
static __thread uint64_t g_lod_entry;

// (the game's heap is at 0x3........ here, not at 0x70........ as in LZA-Recomp: ask the runtime)
static int guest_ptr(uint64_t a) { return a && !(a & 3) && mem_guest_readable(a, 8); }
// The first calls in full, then every 256th, so a log shows that a hook runs and with what.
static int log_this(unsigned n) { return n <= 24 || !(n & 255); }

static int lod_setting_add(Cpu *c, uint64_t addr) {
    uint64_t d = c->x[3];
    if (!guest_ptr(d)) return 0;
    uint32_t n = *(const uint32_t *)(uintptr_t)(d - 4);
    if (n == 0 || n > 3) return 0;
    float *v = (float *)(uintptr_t)d, orig[3] = {0};
    memcpy(orig, v, n * 4);
    for (uint32_t i = 0; i < n; i++) v[i] = orig[i] * g_lod_k;
    g_lod_entry = 0;
    rt_call_original(c, addr);
    memcpy(v, orig, n * 4);   // the scene's own data as it was, should it be read again
    unsigned count = __atomic_add_fetch(&g_lod_n, 1, __ATOMIC_RELAXED);
    if (log_this(count)) {
        float got[3] = {0};
        if (guest_ptr(g_lod_entry)) memcpy(got, (const void *)(uintptr_t)(g_lod_entry + 0x58), n * 4);
        rt_log("[za] drawdist lod #%u: %g %g %g m x%g, registry entry %g %g %g", count, orig[0], orig[1], orig[2],
               g_lod_k, got[0], got[1], got[2]);
    }
    return 1;
}

static int lod_entry_make(Cpu *c, uint64_t addr) {
    rt_call_original(c, addr);
    g_lod_entry = c->x[0];
    return 1;
}

// A FlatBuffers table's field in game memory, 0 when absent.
static uint64_t fb_field(uint64_t t, int idx) {
    uint64_t vt = t - (uint64_t)(int64_t)*(const int32_t *)(uintptr_t)t;
    if (!mem_guest_readable(vt, 4 + 2 * idx + 2)) return 0;
    uint16_t vsize = *(const uint16_t *)(uintptr_t)vt;
    if (4 + 2 * idx + 2 > vsize) return 0;
    uint16_t off = *(const uint16_t *)(uintptr_t)(vt + 4 + 2 * idx);
    return off ? t + off : 0;
}

static int sensor_make(Cpu *c, uint64_t addr) {
    if (!guest_ptr(c->x[2])) return 0;
    uint64_t ref = *(const uint64_t *)(uintptr_t)c->x[2];
    if (!guest_ptr(ref)) return 0;
    uint64_t t = ref + *(const uint32_t *)(uintptr_t)ref;
    if (!guest_ptr(t)) return 0;
    float *f0 = (float *)(uintptr_t)fb_field(t, 0), *f1 = (float *)(uintptr_t)fb_field(t, 1);
    if (!f0) return 0;
    float o0 = *f0, o1 = f1 ? *f1 : 0, k = o0 >= 150 ? 1 : g_sensor_k;
    unsigned count = __atomic_add_fetch(&g_sensor_n, 1, __ATOMIC_RELAXED);
    if (log_this(count))
        rt_log("[za] drawdist props #%u: appear %g m, leave %g m, x%g", count, o0, o1, k);
    if (k == 1) return 0;
    *f0 = o0 * k;
    if (f1 && o1 < 9999) *f1 = o1 * k;
    rt_call_original(c, addr);
    *f0 = o0;
    if (f1) *f1 = o1;
    return 1;
}

static int model_cull_set(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t p = c->x[3];
    if (!guest_ptr(p)) return 0;
    float *v = (float *)(uintptr_t)p;
    // The values are scaled where they are, so data handed over twice must not be scaled twice.
    static struct { uint64_t at; float wrote0, wrote1; } seen[1024];
    unsigned h = (unsigned)(((p >> 2) * 0x9E3779B1u) & 1023);
    unsigned count = __atomic_add_fetch(&g_mcull_n, 1, __ATOMIC_RELAXED);
    float o0 = v[0], o1 = v[1];
    if (seen[h].at == p && seen[h].wrote0 == o0 && seen[h].wrote1 == o1) {
        if (log_this(count)) rt_log("[za] drawdist cull #%u: %g %g m, already scaled", count, o0, o1);
        return 0;
    }
    if (log_this(count)) rt_log("[za] drawdist cull #%u: %g %g m x%g", count, o0, o1, g_mcull_k);
    if (g_mcull_k != 1) {
        v[0] = o0 * g_mcull_k, v[1] = o1 * g_mcull_k;
        seen[h].at = p, seen[h].wrote0 = v[0], seen[h].wrote1 = v[1];
    }
    return 0;
}

static float factor(const char *env, float def) {
    const char *e = getenv(env);
    float k = e && *e ? (float)atof(e) : def;
    return k > 0 && k <= 100 ? k : def;
}

// Called from res_init (resolution.c) before the guest runs. With the setting at 1 and no research variable set,
// nothing is hooked.
void za_drawdist_init(void) {
    if (RT_TOTK || rt_game_version != 202) return;
    const char *s = cfg_get("TOTK_DRAW_DISTANCE");
    float k = s && *s ? (float)atof(s) : 1;
    if (!(k >= 1 && k <= 10)) k = 1;
    float capped = k > 4 ? 4 : k;
    if (k == 1 && !getenv("TOTK_ZA_LOD_K") && !getenv("TOTK_ZA_SENSOR_K") && !getenv("TOTK_ZA_MCULL_K")) return;
    g_lod_k = factor("TOTK_ZA_LOD_K", k);
    g_sensor_k = factor("TOTK_ZA_SENSOR_K", capped);
    g_mcull_k = factor("TOTK_ZA_MCULL_K", capped);
    rt_register_fnhook_at(ZA_LOD_SETTING_ADD, lod_setting_add);
    rt_register_fnhook_at(ZA_LOD_ENTRY_MAKE, lod_entry_make);
    rt_register_fnhook_at(ZA_SENSOR_MAKE, sensor_make);
    rt_register_fnhook_at(ZA_MODEL_CULL_SET, model_cull_set);
    rt_log("[za] draw distance: model detail x%g, small props x%g, model culling x%g", g_lod_k, g_sensor_k, g_mcull_k);
}
