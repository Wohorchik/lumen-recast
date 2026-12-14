// Z-A internal resolution (the three hooks of LZA-Recomp's za_fixes.c, minimal): TOTK_ZA_RES=<w>x<h> makes the game
// size its screen, its render targets and its scene for that output. Off unless set; 1920x1080 is the game's own.
//   0x7001b2fc30 (config read): the info struct's output size (+0x10 w, +0x18 h), the docked screen sizes table
//                0x70031a14e0 and the target size constants (1920x1080 -> w x h, only where they hold 1920x1080).
//   0x7000f59970 (scene renderer): the scene's resolution scale (+0x24c0) is corrected by 1920 / w and 1080 / h.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "fnhook.h"
#include "host.h"
#include "platform/platform.h"

#define ZA_CONFIG_READ 0x7001b2fc30ull
#define ZA_RES_SCALE 0x7000f59970ull
#define ZA_SCREEN_SIZES 0x70031a14e0ull   // u32: handheld w, docked w, handheld h, docked h (1280, 1920, 720, 1080)
#define ZA_PAGE 4096ull

static float g_scene_f = 1.0f;
static uint64_t g_sw = 1920, g_sh = 1080;   // the screen size asked for (TOTK_ZA_RES)

static int prot_rw(uint64_t addr, uint64_t n) {
    return plat_mem_protect(addr & ~(ZA_PAGE - 1), ((addr + n + ZA_PAGE - 1) & ~(ZA_PAGE - 1)) - (addr & ~(ZA_PAGE - 1)),
                            PLAT_PROT_RW);
}

// called from za_drs.c config_hook (one hook per address) after the original ran
void za_res_config(uint64_t info) {
    if (g_sw == 1920 && g_sh == 1080) return;
    uint64_t *w = (uint64_t *)(uintptr_t)(info + 0x10), *h = (uint64_t *)(uintptr_t)(info + 0x18);
    *w = g_sw, *h = g_sh;
    rt_log("[za] screen %llux%llu (TOTK_ZA_RES; the game draws its scene and upscales to it)",
           (unsigned long long)g_sw, (unsigned long long)g_sh);
    uint32_t *t = (uint32_t *)(uintptr_t)ZA_SCREEN_SIZES;
    if (t[1] == 1920 && t[3] == 1080 && prot_rw(ZA_SCREEN_SIZES, 16)) {
        t[1] = (uint32_t)g_sw, t[3] = (uint32_t)g_sh;
        rt_log("[za] docked screen table %ux%u", t[1], t[3]);
    }
    // the render pipeline's target size constants (read when a pipeline is made): full, half and quarter of 1920x1080
    static const struct { uint64_t addr; int kind; uint64_t div; } k[] = {   // kind: 0 u32, 1 u64, 2 f32
        {0x70031a48b0ull, 1, 1}, {0x70031a3478ull, 0, 1}, {0x70031a0ec0ull, 2, 1},
        {0x70031a3a70ull, 1, 2}, {0x70031a1f80ull, 1, 4}, {0x70031a48d0ull, 0, 4},
    };
    for (size_t i = 0; i < sizeof k / sizeof *k; i++) {
        uint64_t ow = 1920 / k[i].div, oh = 1080 / k[i].div, nw = g_sw / k[i].div, nh = g_sh / k[i].div;
        if (!prot_rw(k[i].addr, 16)) continue;
        if (k[i].kind == 1) { uint64_t *v = (uint64_t *)(uintptr_t)k[i].addr; if (v[0] == ow && v[1] == oh) v[0] = nw, v[1] = nh; }
        else if (k[i].kind == 2) { float *v = (float *)(uintptr_t)k[i].addr; if (v[0] == (float)ow && v[1] == (float)oh) v[0] = (float)nw, v[1] = (float)nh; }
        else { uint32_t *v = (uint32_t *)(uintptr_t)k[i].addr; if (v[0] == ow && v[1] == oh) v[0] = (uint32_t)nw, v[1] = (uint32_t)nh; }
    }
}

static int res_scale_hook(Cpu *c, uint64_t addr) {
    uint64_t scene = *(const uint64_t *)(uintptr_t)c->x[0];
    rt_call_original(c, addr);
    float *k = (float *)(uintptr_t)(scene + 0x24c0);
    static int logged;
    if (!logged++) rt_log("[za] scene resolution scale %g %g -> %g %g", k[0], k[1],
                          k[0] * 1920.0f / (float)g_sw, k[1] * 1080.0f / (float)g_sh);
    k[0] *= 1920.0f / (float)g_sw * g_scene_f, k[1] *= 1080.0f / (float)g_sh * g_scene_f;
    return 1;
}

// The screen size asked for by TOTK_ZA_RES (the output size resolution.c then works with); 0 when unset.
int za_res_screen(unsigned *w, unsigned *h) {   // (read from the setting itself: resolution.c asks before res_init)
    const char *r = cfg_get("TOTK_ZA_RES");
    unsigned rw = 0, rh = 0;
    char tail;
    if (!r || !*r || sscanf(r, "%ux%u%c", &rw, &rh, &tail) != 2 || rw < 1280 || rh < 720 || rw > 7680 || rh > 4320) return 0;
    rw &= ~7u, rh &= ~7u;
    if (rw == 1920 && rh == 1080) return 0;
    *w = rw, *h = rh;
    return 1;
}

// Called from res_init (resolution.c) before the guest runs. Nothing changes unless TOTK_ZA_RES=<w>x<h> or
// TOTK_RENDER_SCALE=<pct> is valid.
void za_res_init(void) {
    const char *r = cfg_get("TOTK_ZA_RES");
    if (!r || !*r) return;
    unsigned w = 0, h = 0;
    char tail;
    if (sscanf(r, "%ux%u%c", &w, &h, &tail) != 2 || w < 1280 || h < 720 || w > 7680 || h > 4320) {
        rt_log("[za] TOTK_ZA_RES=%s is not <width>x<height> in 1280x720..7680x4320; off", r);
        return;
    }
    g_sw = w & ~7u, g_sh = h & ~7u;
    if (g_sw == 1920 && g_sh == 1080) return;
    rt_register_fnhook_at(ZA_RES_SCALE, res_scale_hook);
    rt_log("[za] TOTK_ZA_RES=%llux%llu: hooks at config read and scene scale", (unsigned long long)g_sw,
           (unsigned long long)g_sh);
}
