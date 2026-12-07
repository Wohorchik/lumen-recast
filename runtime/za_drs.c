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

#include "cfg.h"
#include "cpu.h"
#include "fnhook.h"
#include "host.h"

#define ZA_SETTING_WRITER 0x7000141c48ull
#define ZA_DRS_CONTROLLER_LO 0x7000112e74ull   // the controller, up to the next function (the getter at 0x7100113488)
#define ZA_DRS_CONTROLLER_HI 0x7000113488ull

static int setting_hook(Cpu *c, uint64_t addr) {
    (void)addr;
    uint64_t lr = c->x[30];   // where the writer was called from
    if (lr <= ZA_DRS_CONTROLLER_LO || lr > ZA_DRS_CONTROLLER_HI) return 0;
    static int n;
    if (n++ < 8) rt_log("[za] TOTK_ZA_NODRS: the dynamic resolution's change of scale skipped (call %d, from %#llx)", n, (unsigned long long)lr);
    return 1;
}

// Called from res_init (resolution.c) before the guest runs. Nothing changes unless TOTK_ZA_NODRS=1.
void za_drs_init(void) {
    if (!rt_knob("ZA_NODRS", "1")) return;
    rt_register_fnhook_at(ZA_SETTING_WRITER, setting_hook);
    rt_log("[za] TOTK_ZA_NODRS: the game's dynamic resolution is held at the full size (the controller's settings writes are skipped)");
}
