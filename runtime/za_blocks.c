// Pokémon Legends: Z-A: the real buildings of Lumiose farther from the player, in place of the simple models.
// TOTK_BUILDING_DISTANCE=1|1.5|2|3 (default 1 = the game's own). Z-A 2.0.2 only.
//
// The city is 5 x 5 blocks of 200 m. A block's buildings and ground are loaded while the player is inside a box around
// its centre (200 m to each side, out again at 205), so only about four blocks are there; every other one is a simple
// model with painted-on windows. This makes the box larger: up to 9 blocks at 1.5x, 16 at 2x, all 25 at 3x. More
// blocks loaded cost memory and draw calls.
//
// Port of the city blocks part of PokeZ-ARecomp's "Loading distance" (runtime/hle/distances.c, commit 34d00ac, MIT,
// Andres Sewell): the update 0x700107a180 reads a block's area each time, so the sizes are larger only while it runs
// and the scene's own numbers are put back. The function's first instructions are checked before anything is hooked.
// A mod that enlarges the same areas in the game's files (400 m and more) is past the limits: not scaled again.
// TOTK_ZA_BLOCK_LOG=1 logs each block's own sizes, also at 1x.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "cpu.h"
#include "fnhook.h"
#include "host.h"

#define ZA_BLOCK_UPDATE 0x700107a180ull

// A group of areas (x0 of the update): its first area and their end, the box around all of them.
// An area: half its sizes to load and to unload (x, y, z, unused), its shape.
enum { G_AREAS = 0x208, G_END = 0x210, G_BOX = 0x260, G_SIZE = 0x280 };
enum { AREA_SIZE = 0xb0, A_IN = 0x30, A_OUT = 0x40, A_SHAPE = 0x50, SHAPE_BOX = 1 };

static const uint32_t prologue[5] = {0xd10383ff, 0xa9087bfd, 0xa9096ffc, 0xa90a67fa, 0xa90b5ff8};
static float g_k = 1;

static int readable(uint64_t a, uint64_t n) { return a && !(a & 3) && mem_guest_readable(a, n); }

// Each group once (up to 64: the city has 25 blocks and their other versions), so the log shows that the hook runs.
static void log_block(uint64_t g, const float *in, const float *out, int scaled) {
    static uint64_t seen[64];
    for (int i = 0; i < 64; i++) {
        uint64_t have = __atomic_load_n(&seen[i], __ATOMIC_RELAXED);
        if (!have && __atomic_compare_exchange_n(&seen[i], &have, g, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
            rt_log("[za] buildings: block %d, load %g m, unload %g m%s", i + 1, in[0], out[0],
                   scaled ? ", scaled" : ", left as it is");
            return;
        }
        if (have == g) return;
    }
}

static int block_update(Cpu *c, uint64_t addr) {
    uint64_t g = c->x[0];
    if (!readable(g, G_SIZE)) return 0;
    uint64_t a = *(const uint64_t *)(uintptr_t)(g + G_AREAS), end = *(const uint64_t *)(uintptr_t)(g + G_END);
    // one box to a block; every other kind of group is left to the game
    if (end != a + AREA_SIZE || !readable(a, AREA_SIZE)) return 0;
    if (*(const uint32_t *)(uintptr_t)(a + A_SHAPE) != SHAPE_BOX) return 0;
    float *in = (float *)(uintptr_t)(a + A_IN), *out = (float *)(uintptr_t)(a + A_OUT);
    float *box = (float *)(uintptr_t)(g + G_BOX);   // min x, y, z, unused, max x, y, z, unused
    // a block of the city: 200 / 205 m. The opening's own places (400 m and more) stay as they are.
    int scale = in[0] >= 100 && out[0] <= 250;
    log_block(g, in, out, scale && g_k > 1);
    if (!scale || g_k <= 1) return 0;
    float was_area[8], was_box[8];
    _Static_assert(A_OUT == A_IN + 16, "in and out are side by side");
    memcpy(was_area, in, sizeof was_area);
    memcpy(was_box, box, sizeof was_box);
    for (int i = 0; i < 3; i++) {
        float middle = (box[i] + box[4 + i]) / 2, half = (box[4 + i] - box[i]) / 2 * g_k;
        in[i] *= g_k;
        out[i] *= g_k;
        box[i] = middle - half;
        box[4 + i] = middle + half;
    }
    rt_call_original(c, addr);   // one thread has the group at a time
    memcpy(in, was_area, sizeof was_area);
    memcpy(box, was_box, sizeof was_box);
    return 1;
}

static float factor(const char *s) {
    float k = s && *s ? (float)atof(s) : 1;
    return k >= 1 && k <= 3 ? k : 1;
}

// Called from res_init (resolution.c), after the modules are loaded and before the guest runs. At 1 nothing is hooked,
// unless TOTK_ZA_BLOCK_LOG=1 asks for the game's own sizes in the log.
void za_blocks_init(void) {
    if (RT_TOTK || rt_game_version != 202) return;
    g_k = factor(cfg_get("TOTK_BUILDING_DISTANCE"));
    const char *log = getenv("TOTK_ZA_BLOCK_LOG");
    if (g_k <= 1 && !(log && *log == '1')) return;
    if (!mem_guest_readable(ZA_BLOCK_UPDATE, sizeof prologue) ||
        memcmp((const void *)(uintptr_t)ZA_BLOCK_UPDATE, prologue, sizeof prologue)) {
        rt_log("[za] buildings: the code at %#llx is not the one expected, the game's own distance stays",
               (unsigned long long)ZA_BLOCK_UPDATE);
        return;
    }
    rt_register_fnhook_at(ZA_BLOCK_UPDATE, block_update);
    if (g_k > 1) rt_log("[za] building distance x%g", g_k);
}
