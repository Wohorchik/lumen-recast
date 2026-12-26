// Pokémon Legends: Z-A: small props (rocks, pots, item lights) appear farther from the player.
// TOTK_PROP_DISTANCE=1|2|3|4 (default 1 = the game's own, about 70 m). Z-A 2.0.2 only.
//
// Port of the small-prop part of LZA-Recomp's "Draw Distance (Detail)" (runtime/hle/za_fixes.c, sensor_make, branch
// LegendsZA, MrWifi1143, MIT): the factory 0x70010e3ed0 (x2 -> a FlatBuffer {0 realize, 1 unrealize, ..}) says how near
// the player a block's group of props appears and leaves. The two distances are multiplied only while the factory
// runs and the scene's own data is put back. Only the game's own pairs below 150 m are changed (read from a 2.0.2 log):
// longer groups would bring in the city, and a pair that is not listed is left as it is.
// The address is the Ghidra one minus 1 << 32.
//
// Research: TOTK_ZA_PROP_CULL_K also multiplies the two distances of trinity_ModelCullingSetting (0x70010930d4, x3:
// two floats), past which a loaded model is not drawn.
#include <stdint.h>
#include <stdlib.h>

#include "cfg.h"
#include "cpu.h"
#include "fnhook.h"
#include "host.h"

#define ZA_SENSOR_MAKE 0x70010e3ed0ull
#define ZA_MODEL_CULL_SET 0x70010930d4ull

static const float known[][2] = {{70, 75}, {55, 80}, {55, 99999}, {80, 99999}, {110, 165}};
static float g_k = 1, g_cull_k = 1;
static unsigned g_seen, g_scaled, g_culls;

// The game's heap is at 0x3........ here, not at 0x70........ as in LZA-Recomp: ask the runtime.
static int guest_ptr(uint64_t a) { return a && !(a & 3) && mem_guest_readable(a, 8); }

// A FlatBuffers table's field in game memory, 0 when absent.
static uint64_t fb_field(uint64_t t, int idx) {
    uint64_t vt = t - (uint64_t)(int64_t)*(const int32_t *)(uintptr_t)t;
    if (!mem_guest_readable(vt, 4 + 2 * idx + 2)) return 0;
    uint16_t vsize = *(const uint16_t *)(uintptr_t)vt;
    if (4 + 2 * idx + 2 > vsize) return 0;
    uint16_t off = *(const uint16_t *)(uintptr_t)(vt + 4 + 2 * idx);
    return off ? t + off : 0;
}

// Each pair of distances the game asks for, once: what a log needs to show which groups there are.
static void log_pair(float in, float out, int scaled) {
    static uint64_t pairs[32];
    union { float f[2]; uint64_t u; } p = {{in, out}};
    for (int i = 0; i < 32; i++) {
        uint64_t have = __atomic_load_n(&pairs[i], __ATOMIC_RELAXED);
        if (have == p.u) return;
        if (!have && __atomic_compare_exchange_n(&pairs[i], &have, p.u, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            rt_log("[za] props: group distances %g/%g m%s", in, out, scaled ? ", scaled" : ", left as they are");
            return;
        }
        if (have == p.u) return;
    }
}

static int sensor_make(Cpu *c, uint64_t addr) {
    if (!guest_ptr(c->x[2])) return 0;
    uint64_t ref = *(const uint64_t *)(uintptr_t)c->x[2];
    if (!guest_ptr(ref)) return 0;
    uint64_t t = ref + *(const uint32_t *)(uintptr_t)ref;
    if (!guest_ptr(t)) return 0;
    float *in = (float *)(uintptr_t)fb_field(t, 0), *out = (float *)(uintptr_t)fb_field(t, 1);
    if (!in) return 0;
    float in0 = *in, out0 = out ? *out : 0;
    int scale = 0;
    for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++)
        if (g_k > 1 && in0 == known[i][0] && out0 == known[i][1]) scale = 1;
    unsigned seen = __atomic_add_fetch(&g_seen, 1, __ATOMIC_RELAXED);
    unsigned scaled = scale ? __atomic_add_fetch(&g_scaled, 1, __ATOMIC_RELAXED) : __atomic_load_n(&g_scaled, __ATOMIC_RELAXED);
    log_pair(in0, out0, scale);
    if (!(seen & 255)) rt_log("[za] props: %u groups made, %u scaled x%g", seen, scaled, g_k);
    if (!scale) return 0;
    float want_in = in0 * g_k, want_out = out && out0 < 9999 ? out0 * g_k : out0;
    *in = want_in;
    if (out) *out = want_out;
    rt_call_original(c, addr);
    if (scaled <= 4) rt_log("[za] props: group made with %g/%g m instead of %g/%g", want_in, want_out, in0, out0);
    *in = in0;
    if (out) *out = out0;
    return 1;
}

// The values are changed where they are, so data handed over twice must not be multiplied twice.
static int model_cull_set(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t p = c->x[3];
    if (!guest_ptr(p)) return 0;
    float *v = (float *)(uintptr_t)p;
    static struct { uint64_t at; float a, b; } done[1024];
    unsigned h = (unsigned)(((p >> 2) * 0x9E3779B1u) & 1023);
    if (done[h].at == p && done[h].a == v[0] && done[h].b == v[1]) return 0;
    unsigned n = __atomic_add_fetch(&g_culls, 1, __ATOMIC_RELAXED);
    if (n <= 16 || !(n & 255)) rt_log("[za] props: model culling #%u: %g/%g m x%g", n, v[0], v[1], g_cull_k);
    if (g_cull_k != 1) {
        v[0] *= g_cull_k, v[1] *= g_cull_k;
        done[h].at = p, done[h].a = v[0], done[h].b = v[1];
    }
    return 0;
}

static float factor(const char *s) {
    float k = s && *s ? (float)atof(s) : 1;
    return k >= 1 && k <= 4 ? k : 1;
}

// Called from res_init (resolution.c) before the guest runs. With both factors at 1 nothing is hooked, unless
// TOTK_ZA_PROP_LOG=1 asks for the game's own distances in the log.
void za_props_init(void) {
    if (RT_TOTK || rt_game_version != 202) return;
    g_k = factor(cfg_get("TOTK_PROP_DISTANCE"));
    g_cull_k = factor(getenv("TOTK_ZA_PROP_CULL_K"));
    const char *log = getenv("TOTK_ZA_PROP_LOG");
    int want_log = log && *log == '1';
    if (g_k > 1 || want_log) rt_register_fnhook_at(ZA_SENSOR_MAKE, sensor_make);
    if (g_cull_k > 1 || want_log) rt_register_fnhook_at(ZA_MODEL_CULL_SET, model_cull_set);
    if (g_k > 1 || g_cull_k > 1) rt_log("[za] small object distance x%g (model culling x%g)", g_k, g_cull_k);
}
