// Z-A NPC budgets: the game keeps two limits on how many NPCs a scene streams in, 20 and 25 in version 2.0.2, which
// is why townspeople pop in on the station and in the streets. Raising both to 64 loads more of them.
// Behaviour taken from lucabravi/MonZaMac (runtime/za_mods.c, the NPC capacity patch, MIT), itself derived from
// Hexveil404/PokeZ-ARecomp (MIT); the code here is written independently.
//   * a u32 at main+0x610b878 (20 -> 64);
//   * a u32 at *(main+0x610b858)+0x310 (25 -> 64), where the pointer must be 8-aligned and point into readable memory.
// Both are in the version 2.0.2 image (build id b1f12fd919eae86a), so only a Z-A 2.0.2 build touches them. Applied on
// every present, as the game may set the values again when a scene loads; a value is replaced only if it still holds
// what was read. TOTK_NPC_BUDGET=0 switches it off; a decimal number from 25 to 256 sets the target (default 64, a
// smaller number gives 25, anything that is not a number gives the default).
#include <stdatomic.h>
#include <stdint.h>
#include <stdlib.h>

#include "cfg.h"
#include "host.h"
#include "layout.h"
#include "platform/platform.h"

#define RT_ZA_202 (!RT_TOTK && rt_game_version == 202)

enum { NPC_DEFAULT = 64, NPC_MAX = 256, SITE_DIRECT = 0x610b878, SITE_PTR = 0x610b858, PTR_FIELD = 0x310, DIRECT_OLD = 20, FIELD_OLD = 25 };

static int target = -1;   // 0 off, else the budget; -1 before the first read

static void raise_budget(uint64_t addr, uint32_t old, uint32_t want, int *logged, const char *what) {
    uint32_t v;
    if (!mem_guest_readable(addr, 4) || !plat_mem_read(addr, &v, 4) || v < old || v >= want) return;   // done already
    // a guest thread that stores in between wins; the data pages of the image and the heap are writable
    if (!atomic_compare_exchange_strong_explicit((_Atomic uint32_t *)(uintptr_t)addr, &v, want, memory_order_relaxed,
                                                 memory_order_relaxed))
        return;
    if (!*logged) {
        *logged = 1;
        rt_log("za npc budget: %s %u -> %u", what, v, want);
    }
}

void za_npc_present(void) {
    if (target < 0) {
        const char *e = cfg_get("TOTK_NPC_BUDGET");
        char *end = NULL;
        long n = e && *e ? strtol(e, &end, 10) : NPC_DEFAULT;
        if (e && *e && (end == e || *end)) n = NPC_DEFAULT;
        target = !(RT_ZA_202) ? 0 : n == 0 ? 0 : n < FIELD_OLD ? FIELD_OLD : n > NPC_MAX ? NPC_MAX : (int)n;
        if (!(RT_ZA_202)) rt_log("za npc budget: not Z-A 2.0.2, off");
        else if (target) rt_log("za npc budget: %d", target);
        else rt_log("za npc budget: off");
    }
    if (!target) return;
    static int log_a, log_b;
    raise_budget(MOD_MAIN_BASE + SITE_DIRECT, DIRECT_OLD, (uint32_t)target, &log_a, "main+0x610b878");
    uint64_t p = 0;
    if (plat_mem_read(MOD_MAIN_BASE + SITE_PTR, &p, 8) && p && !(p & 7) && mem_guest_readable(p + PTR_FIELD, 4))
        raise_budget(p + PTR_FIELD, FIELD_OLD, (uint32_t)target, &log_b, "*(main+0x610b858)+0x310");
}
