// Z-A internal resolution (the three hooks of LZA-Recomp's za_fixes.c, minimal): TOTK_ZA_RES=<w>x<h> makes the game
// size its screen, its render targets and its scene for that output. Off unless set; 1920x1080 is the game's own.
//   0x7001b2fc30 (config read): the info struct's output size (+0x10 w, +0x18 h), the docked screen sizes table
//                0x70031a14e0 and the target size constants (1920x1080 -> w x h, only where they hold 1920x1080).
//   0x7000f59970 (scene renderer): the scene's resolution scale (+0x24c0) is corrected by 1920 / w and 1080 / h.
// TOTK_ULTRAWIDE=1 (off by default; read at start): a window wider than 16:9 (fullscreen: the display) makes the screen
// that shape, Hor+ - the same height (TOTK_ZA_RES's, else 1080), the world seen wider. The scene cameras of the game's
// 16:9 get the screen's aspect (0x70018cff60, below) and the interface stays in a centred 16:9 box (vk_exec_draw.c
// wide_box). After LZA-Recomp b228d46 (MIT).
#include <math.h>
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
#define ZA_CAM_UPDATE 0x70018cff60ull   // the render camera update (x0 = the camera): +0x19c field of view, +0x1a0 aspect

int gfx_cfg_fullscreen(void);              // (gfx_present.c) TOTK_FULLSCREEN
void gfx_cfg_window_size(int *w, int *h);  // (gfx_present.c) TOTK_WINDOW_SIZE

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
    rt_log("[za] screen %llux%llu (TOTK_ZA_RES / TOTK_ULTRAWIDE; the game draws its scene and upscales to it)",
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

// TOTK_ZA_RES as <w>x<h> in range (multiples of 8); 0 when unset or not valid.
static int za_res_parse(unsigned *w, unsigned *h) {
    const char *r = cfg_get("TOTK_ZA_RES");
    unsigned rw = 0, rh = 0;
    char tail;
    if (!r || !*r || sscanf(r, "%ux%u%c", &rw, &rh, &tail) != 2 || rw < 1280 || rh < 720 || rw > 7680 || rh > 4320) return 0;
    *w = rw & ~7u, *h = rh & ~7u;
    return 1;
}

// TOTK_ULTRAWIDE: the shape the screen takes - the display's when fullscreen, else the window's (TOTK_WINDOW_SIZE), as
// the game starts (both RESTART: the game makes its targets once). 0 when off or not wider than 16:9 (a taller window
// keeps 16:9, with bars).
static double wide_aspect(void) {
    static int done;
    static double a;
    if (done) return a;
    done = 1;
    if (!cfg_bool("TOTK_ULTRAWIDE")) return a = 0;
    int w = 0, h = 0;
    if (!gfx_cfg_fullscreen() || !plat_screen_size(&w, &h) || w <= 0 || h <= 0) gfx_cfg_window_size(&w, &h);
    double r = h > 0 ? (double)w / h : 0;
    if (r <= 16.0 / 9.0 * 1.005) {
        rt_log("[za] ultrawide: the %s is %dx%d, not wider than 16:9 - 16:9 as before", gfx_cfg_fullscreen() ? "display" : "window", w, h);
        return a = 0;
    }
    return a = r;
}

// The screen size: TOTK_ZA_RES's (else the game's 1920x1080), made as wide as the window by TOTK_ULTRAWIDE (its
// height kept; one TOTK_ZA_RES already wider than 16:9 stays). 0 when it is the game's own 1920x1080.
static int screen_size(unsigned *w, unsigned *h) {
    unsigned rw = 1920, rh = 1080;
    za_res_parse(&rw, &rh);
    double a = wide_aspect();
    if (a > 0 && (double)rw / rh <= 16.0 / 9.0 * 1.005) {
        rw = (unsigned)(rh * a + 0.5) & ~7u;
        if (rw > 7680) rh = (unsigned)(rh * 7680.0 / rw) & ~7u, rw = 7680;
    }
    if (rw == 1920 && rh == 1080) return 0;
    *w = rw, *h = rh;
    return 1;
}

// The screen size asked for by TOTK_ZA_RES / TOTK_ULTRAWIDE (the output size resolution.c then works with); 0 when unset.
int za_res_screen(unsigned *w, unsigned *h) {   // (read from the settings themselves: resolution.c asks before res_init)
    return screen_size(w, h);
}

// TOTK_ULTRAWIDE on and the screen wider than 16:9: its size (the interface goes into a centred 16:9 box of it); else 0.
int za_wide_box(unsigned *w, unsigned *h) {
    static int on = -1;
    static unsigned bw, bh;
    if (on < 0) on = wide_aspect() > 0 && screen_size(&bw, &bh) && (double)bw / bh > 16.0 / 9.0 * 1.005;
    if (on) *w = bw, *h = bh;
    return on;
}

// Ultrawide: the render camera update serves every camera of a frame - the scene's, the shadows', reflections' - and
// builds each one's projection from its vertical field of view and its aspect inside, so the aspect is set before it
// runs, on the cameras at the game's 16:9 only (a shadow map's or a reflection's of another shape keep theirs). Hor+:
// the vertical field of view stays, the sides see more.
static float g_wide_cam;
static int wide_cam_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    float *a = (float *)(uintptr_t)(c->x[0] + 0x1a0);
    if (fabsf(*a - 16.0f / 9.0f) < 0.002f) {
        static int said;
        if (!said++) rt_log("[za] ultrawide: scene camera aspect %.4f -> %.4f (field of view %.1f degrees high)", *a,
                            g_wide_cam, a[-1] * 57.29578f);
        *a = g_wide_cam;
    }
    return 0;   // the body runs, with the aspect set
}

// The Z-A Royale card photo. The game captures it at the layout's size (852x444) times screen width / 1920 and saves it
// as BC1 into a save block of 189144 bytes, which holds 852x444 only: a larger screen's photo was saved cut off. A
// capture that does not fit the block is made at the game's own size: the sizes are set back, and the copy that takes
// that part of the screen into the capture still reads all of it and scales it down (za_photo_copy).
#define ZA_PHOTO_CAPTURE 0x7002bf9c54ull   // the card photo sets up its capture
#define ZA_CAPTURE_TARGETS 0x7002d66a74ull // the capture's size and place are set, its targets are not yet made
#define ZA_CAPTURE_SIZE 0x70061365c0ull    // u32 width, height; i32 x, y on the screen
#define ZA_PHOTO_BLOCK 189144ull
static _Thread_local int g_photo;
static struct { int x, y, w, h, sw, sh; } g_copy;   // the screen copy to widen: place, size set, size to read

static int photo_capture_hook(Cpu *c, uint64_t addr) {
    g_photo = 1;
    rt_call_original(c, addr);
    g_photo = 0;
    return 1;
}

static int photo_size_hook(Cpu *c, uint64_t addr) {
    (void)c, (void)addr;
    uint32_t *s = (uint32_t *)(uintptr_t)ZA_CAPTURE_SIZE;
    if (!g_photo || (uint64_t)s[0] * s[1] / 2 <= ZA_PHOTO_BLOCK) return 0;
    // the game rounded the scaled size down to a multiple of 4, so rounding up here gives the layout's size back
    uint32_t w = (uint32_t)(((s[0] * 1920ull + g_sw - 1) / g_sw + 3) & ~3ull), h = (uint32_t)(((s[1] * 1920ull + g_sw - 1) / g_sw + 3) & ~3ull);
    rt_log("[za] card photo %ux%u does not fit its save block: saved at %ux%u", s[0], s[1], w, h);
    g_copy.x = (int)s[2], g_copy.y = (int)s[3], g_copy.w = (int)w, g_copy.h = (int)h;
    g_copy.sw = (int)s[0], g_copy.sh = (int)s[1];
    s[0] = w, s[1] = h;
    return 0;
}

// Called for each texture copy (nvn_api_cmd.c) with the source width and region and the destination region: the card
// photo's copy, once after its capture was set up, takes the whole part of the screen and filters it to the smaller size.
int za_photo_copy(int src_width, int x, int y, int *w, int *h, int dst_w, int dst_h) {
    if (!g_copy.w || (uint64_t)src_width != g_sw || x != g_copy.x || y != g_copy.y || *w != g_copy.w || *h != g_copy.h ||
        dst_w != g_copy.w || dst_h != g_copy.h)
        return 0;
    *w = g_copy.sw, *h = g_copy.sh;
    g_copy.w = 0;
    return 1;
}

// Called from res_init (resolution.c) before the guest runs. Nothing changes unless TOTK_ZA_RES=<w>x<h> is valid or
// TOTK_ULTRAWIDE=1 with a window wider than 16:9.
void za_res_init(void) {
    const char *r = cfg_get("TOTK_ZA_RES");
    unsigned w = 0, h = 0;
    if (r && *r && !za_res_parse(&w, &h))
        rt_log("[za] TOTK_ZA_RES=%s is not <width>x<height> in 1280x720..7680x4320; off", r);
    if (!screen_size(&w, &h)) return;
    g_sw = w, g_sh = h;
    rt_register_fnhook_at(ZA_RES_SCALE, res_scale_hook);
    if (g_sw > 1920) {
        rt_register_fnhook_at(ZA_PHOTO_CAPTURE, photo_capture_hook);
        rt_register_fnhook_at(ZA_CAPTURE_TARGETS, photo_size_hook);
    }
    rt_log("[za] screen %llux%llu: hooks at config read and scene scale", (unsigned long long)g_sw, (unsigned long long)g_sh);
    unsigned bw, bh;
    if (za_wide_box(&bw, &bh)) {
        g_wide_cam = (float)((double)bw / bh);
        rt_register_fnhook_at(ZA_CAM_UPDATE, wide_cam_hook);
        rt_log("[za] ultrawide: screen %ux%u, %.3f x 16:9, scene camera aspect %.4f; interface in a centred 16:9 box", bw,
               bh, (double)bw / bh / (16.0 / 9.0), (double)g_wide_cam);
    }
}
