// Resolution settings. This game has no resolution patch sets (recomp/patches-v202.txt), so it composes its frame at
// 1920x1080 and its 3D scene at the size it picks itself, whatever the settings say. What the settings still do:
// - TOTK_OUTPUT_RES, TOTK_RENDER_SCALE and TOTK_SHADOW_RES above the game's own sizes add to the application pool
//   (res_heap_extra_bytes), as does TOTK_TEX_HEAP_EXTRA_MB, which also raises the heap cap (memory.c mem_init).
// - TOTK_OUTPUT_RES is the picture shape the movie player and the RomFS overlay ask for (res_wanted).
// - A TOTK_DLSS mode other than dlaa biases texture filtering (res_dlss_lod_bias).
#ifndef _WIN32
#include <dirent.h>
#endif
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "host.h"
#include "platform/platform.h"
#include "vk_dlaa.h"

#define BASE_W 1920
#define BASE_H 1080
#define SCENE_W 1600
#define SCENE_H 900
#define DTA_KIB 113664u      // DynamicTextureAllocatorMem, shipped
#define SCENE_MAX 4096       // per side, as MacNativeGames' TOTK_RENDER_RES
#define SHADOW_BASE 960      // the sun shadow map's base size (its cascades: a D16 array of 4 layers)

static struct {
    int decided;
    unsigned ow, oh, sw, sh;   // output and scene
    int scene_set;             // the scene differs from the game's 5/6 of the output
    unsigned shadow;           // fixed sun shadow map size (TOTK_SHADOW_RES), 0: the game's own
    double dlss_k;             // TOTK_DLSS quality/balanced/performance/ultra_performance: the scene's share of the output, else 0
} R;

// The scene size is decided before the device exists, so NGX cannot be asked yet. NGX loads DLSS from nvngx_dlss.dll
// next to lumen.exe on Windows, libnvidia-ngx-dlss.so.<version> next to totk on Linux (vk_dlaa.c vk_dlaa_init):
// without that file DLSS never runs, and a DLSS mode would leave the game's plain scaling at 50..67 % of the output.
// NGX also needs the NVIDIA driver's own NGX core (vk_dlaa.c: the NGXCore registry key on Windows, the nvidia kernel
// driver on Linux): with the DLL copied beside the game on an AMD or Intel machine the scene must not shrink either.
static int ngx_core(void) {
#ifdef _WIN32
    char core[1024];
    return plat_ngx_core_path(core, sizeof core) && plat_file_exists(core);
#else
    return plat_file_exists("/proc/driver/nvidia/version");
#endif
}

static int dlss_dll(void) {
#ifdef _WIN32
    char exe[1024], path[1024 + 32];
    if (!plat_exe_path(exe, sizeof exe)) return 1;
    char *last = plat_last_sep(exe);
    if (!last) return 1;
    snprintf(path, sizeof path, "%.*s/nvngx_dlss.dll", (int)(last - exe), exe);
    return plat_file_exists(path);
#else
    char exe[1024];
    if (!plat_exe_path(exe, sizeof exe)) return 1;
    char *last = plat_last_sep(exe);
    if (!last) return 1;
    *last = 0;
    DIR *d = opendir(exe);
    if (!d) return 1;
    int found = 0;
    for (struct dirent *e; !found && (e = readdir(d));)
        found = !strncmp(e->d_name, "libnvidia-ngx-dlss.so.", 22);
    closedir(d);
    return found;
#endif
}

// The scene size for a share k of the output, within SCENE_MAX per side.
static void scene_for(double k, unsigned *w, unsigned *h) {
    double sw = R.ow * k, sh = R.oh * k;
    double fit = fmin(1.0, fmin(SCENE_MAX / sw, SCENE_MAX / sh));
    *w = (unsigned)(sw * fit + 0.5);
    *h = (unsigned)(sh * fit + 0.5);
}

// The scene's share of the output for a TOTK_DLSS mode; 0 for dlaa (the scene keeps render_scale), while DLSS/DLAA is off
// (the mode the menu still holds would shrink the scene for the plain upscaler) and where DLSS cannot run (dlss_dll).
// With scene_upscaler=fsr3 the same modes size the scene for FSR 3.1, which needs none of NVIDIA's libraries.
static double dlss_share(const char *m) {
    static const struct { const char *name; double k; } dlss[] = {
        {"quality", 2.0 / 3.0}, {"balanced", 0.58}, {"performance", 0.5}, {"ultra_performance", 1.0 / 3.0}};
    static int dll = -1;
    static int fsr3 = -1;   // read once, as vk_dlaa.c does: the setting takes effect at the next start
    if (fsr3 < 0) fsr3 = !strcmp(cfg_value("TOTK_SCENE_UPSCALER"), "fsr3");
    if (!cfg_bool("TOTK_DLAA")) return 0;
    for (int i = 0; i < (int)(sizeof dlss / sizeof dlss[0]); i++)
        if (!strcmp(m, dlss[i].name)) {
            if (fsr3) return dlss[i].k;
            if (dll < 0 && !(dll = dlss_dll())) {
#ifdef _WIN32
                rt_log("resolution: DLSS %s needs nvngx_dlss.dll next to lumen.exe, which is missing: the scene follows "
                       "render_scale", m);
#else
                rt_log("resolution: DLSS %s needs libnvidia-ngx-dlss.so.<version> next to totk, which is missing: the "
                       "scene follows render_scale", m);
#endif
            } else if (dll == 1 && !(dll = ngx_core() ? 2 : 0)) {   // 2: both checked
                rt_log("resolution: DLSS %s needs an NVIDIA GPU and driver (no NGX core found): the scene follows "
                       "render_scale", m);
            }
            return dll ? dlss[i].k : 0;
        }
    return 0;
}

int za_res_screen(unsigned *w, unsigned *h);
static void decide(void) {
    if (R.decided) return;
    R.decided = 1;
    R.ow = BASE_W;
    R.oh = BASE_H;
    const char *o = cfg_value("TOTK_OUTPUT_RES");
    unsigned w = 0, h = 0;
    char tail;
    if (sscanf(o, "%ux%u%c", &w, &h, &tail) == 2 && w >= 1280 && h >= 720 && w <= 7680 && h <= 4320) {
        R.ow = w & ~1u;
        R.oh = h & ~1u;
    } else {
        rt_log("resolution: TOTK_OUTPUT_RES=%s is not <width>x<height> in 1280x720..7680x4320; 1920x1080", o);
    }
    {   // TOTK_ZA_RES: the game itself sizes its screen and targets so
        unsigned zw, zh;
        if (za_res_screen(&zw, &zh)) R.ow = zw, R.oh = zh;
    }
    const char *s = cfg_value("TOTK_RENDER_SCALE");
    double k = 5.0 / 6.0;
    if (strcmp(s, "game")) {
        char *end;
        double pct = strtod(s, &end);
        if (end != s && !*end && pct >= 25 && pct <= 400) {
            k = pct / 100.0;
            R.scene_set = 1;
        } else {
            rt_log("resolution: TOTK_RENDER_SCALE=%s is not game or a percentage 25..400; game", s);
        }
    }
    // A DLSS mode other than dlaa stands for its own scene size here, in the pool and in the mip bias.
    const char *m = cfg_value("TOTK_DLSS");
    R.dlss_k = dlss_share(m);
    if (R.dlss_k) rt_log("resolution: DLSS %s: texture filtering for a scene at %.0f %% of the output", m, R.dlss_k * 100);
    double sk = R.dlss_k ? R.dlss_k : k;
    if (R.dlss_k || R.ow * sk > SCENE_MAX || R.oh * sk > SCENE_MAX) R.scene_set = 1;
    scene_for(sk, &R.sw, &R.sh);
    const char *sr = cfg_value("TOTK_SHADOW_RES");
    if (strcmp(sr, "game")) {
        unsigned n = (unsigned)atoi(sr);
        if (n >= 256 && n <= 4096 && !(n & 7)) R.shadow = n;
        else rt_log("resolution: TOTK_SHADOW_RES=%s is not game or a size 256..4096 (a multiple of 8); game", sr);
    }
}

// Texture heap for a sun shadow map above the base size: the four layers of 2 bytes, three maps in flight (the engine
// makes the array anew each frame).
static uint64_t shadow_kib(void) {
    return R.shadow > SHADOW_BASE ? ((uint64_t)R.shadow * R.shadow - SHADOW_BASE * SHADOW_BASE) * 8 * 3 / 1024 : 0;
}

static int bigger(void) {
    decide();
    return R.ow != BASE_W || R.oh != BASE_H || R.scene_set || shadow_kib();
}

static uint64_t res_heap_extra_kib(void) {
    if (!bigger()) return 0;
    double grow = fmax(0.0, (double)R.ow * R.oh / (BASE_W * BASE_H) - 1.0) +
                  fmax(0.0, (double)R.sw * R.sh / (SCENE_W * SCENE_H) - 1.0);
    uint64_t kib = grow > 0 ? (uint64_t)ceil(DTA_KIB * (1.0 + grow) / 1024.0) * 1024 - DTA_KIB : 0;
    return kib + ((shadow_kib() + 1023) & ~1023ull);   // whole MiB
}

uint64_t res_heap_extra_bytes(void) { return ((res_heap_extra_kib() << 10) + 0x1fffff) & ~0x1fffffull; }

// TOTK_TEX_HEAP_EXTRA_MB (0 to 4096): the pool and the heap cap grow by this much (memory.c mem_init).
static uint64_t cfg_tex_heap_kib(void) {
    const char *v = cfg_get("TOTK_TEX_HEAP_EXTRA_MB");
    if (!v || !*v) return 0;
    char *end;
    long mb = strtol(v, &end, 10);
    if (end == v || *end || mb < 0 || mb > 4096) {
        static int logged;
        if (!logged++) rt_log("resolution: TOTK_TEX_HEAP_EXTRA_MB=%s is not 0..4096; 0", v);
        return 0;
    }
    return (uint64_t)mb << 10;
}

uint64_t res_tex_heap_extra_bytes(void) { return ((cfg_tex_heap_kib() << 10) + 0x1fffff) & ~0x1fffffull; }

// ---- start
void za_res_init(void);
void za_drs_init(void);   // (za_drs.c: TOTK_ZA_NODRS pins the game's dynamic resolution to the full target; off by default)

void za_props_init(void);   // (za_props.c: TOTK_PROP_DISTANCE)

void za_blocks_init(void);   // (za_blocks.c: TOTK_BUILDING_DISTANCE)

void res_init(void) {
    za_res_init();
    za_drs_init();
    za_props_init();
    za_blocks_init();
    decide();
    unsigned zw, zh;
    if (za_res_screen(&zw, &zh)) rt_log("resolution: the game is asked for a %ux%u screen (TOTK_ZA_RES / TOTK_ULTRAWIDE)", zw, zh);
    else rt_log("resolution: the game's own (output 1920x1080, scene 1600x900)");
}

// DLSS upscaling: textures are sampled for the output's resolution, not the scene's (NVIDIA's DLSS guide: a mip bias
// of log2(render / output)), so their detail survives the scaling. 0 without a DLSS mode.
float res_dlss_lod_bias(void) {
    // Read at each call, like res_scene_share: R.dlss_k stays the start-up mode (the pool and target sizes).
    double k = dlss_share(cfg_value("TOTK_DLSS"));
    return k ? (float)log2(k) : 0.0f;
}

double za_scene_share(void);   // (za_drs.c: TOTK_ZA_SCENE_SCALE)

// The share of the full-size targets the game's scene is drawn at, live: a DLSS mode other than dlaa (while DLAA runs and
// the DLSS library is there) stands for its own share, else TOTK_ZA_SCENE_SCALE; 0: the game's own sizes.
double res_scene_share(void) {
    double k = vk_dlaa_usable() ? dlss_share(cfg_value("TOTK_DLSS")) : 0;
    return k > 0 ? k : za_scene_share();
}

// 16:9 within 1% (1366x768 counts): the shape the game's own layouts and camera are made for.
int res_is_16x9(unsigned w, unsigned h) {
    double rel = ((double)w / h) / ((double)BASE_W / BASE_H);
    return rel >= 0.99 && rel <= 1.01;
}

// The game resolution asks for a romfs-patches-<w>x<h> overlay: it is not 16:9 and the game version has the camera
// aspect patch (set aspect); the UI layouts of another shape only fit a camera that follows the same shape.
int res_wants_wide_overlay(const unsigned out[2]) {
    return !res_is_16x9(out[0], out[1]) && rt_patch_set("aspect") >= 0;
}

void res_wanted(unsigned out[2]) {
    decide();
    out[0] = R.ow, out[1] = R.oh;
}

// The output and scene sizes in effect: the game's own, or the screen TOTK_ZA_RES asks the game for.
void res_sizes(unsigned out[2], unsigned scene[2]) {
    unsigned zw, zh;   // (not TOTK_OUTPUT_RES: the game draws 1920x1080 targets whatever the display is)
    if (za_res_screen(&zw, &zh)) out[0] = zw, out[1] = zh;
    else out[0] = BASE_W, out[1] = BASE_H;
    scene[0] = SCENE_W, scene[1] = SCENE_H;
}
